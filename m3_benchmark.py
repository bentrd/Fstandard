"""Compare one-bit reveal policies on small, self-contained CNF frames.

Run with python3 -B m3_benchmark.py. The graph-only position is sent once per
frame. The value-aware position is sent per assignment. Every mode derives the
rank width from an exact model count and caches counts for one whole frame.
"""

import json
import platform
import random
import struct
import subprocess
from collections import Counter as Histogram
from dataclasses import dataclass
from statistics import median
from time import perf_counter_ns

from m3_count import Counter, rank, restrict, unrank


MODES = ("no_reveals", "graph_only", "actual_values")
HEADER = struct.Struct(">4sBBHH")  # Format, mode, variables, clauses, assignments.
MAGIC = b"M3\x01\0"
ROWS = 48
REPEATS = 11


@dataclass(frozen=True)
class Formula:
    variables: tuple[int, ...]
    clauses: tuple[tuple[int, ...], ...]


def graph_score(clauses):
    """Score residual components and literal count without model counting."""
    graph = {}
    for clause in clauses:
        scope = {abs(literal) for literal in clause}
        for variable in scope:
            graph.setdefault(variable, set()).update(scope)
    unseen = set(graph)
    work = 0
    while unseen:
        stack = [unseen.pop()]
        size = 0
        while stack:
            variable = stack.pop()
            size += 1
            neighbors = graph[variable] & unseen
            unseen.difference_update(neighbors)
            stack.extend(neighbors)
        work += size * size
    return work, sum(map(len, clauses))


def branch_scores(formula):
    return {
        variable: tuple(graph_score(restrict(formula.clauses, literal))
                        for literal in (-variable, variable))
        for variable in formula.variables
    }


def graph_choice(scores):
    # Equal weight on both hypothetical values and a stable variable-order tie-break.
    return min(scores, key=lambda variable: tuple(map(sum, zip(*scores[variable]))))


def condition(formula, variable, value):
    if variable is None:
        return formula
    literal = variable if value else -variable
    free = tuple(other for other in formula.variables if other != variable)
    return Formula(free, restrict(formula.clauses, literal))


class BitWriter:
    def __init__(self):
        self.value = 0
        self.width = 0

    def write(self, value, width):
        self.value = (self.value << width) | value
        self.width += width

    def finish(self):
        padding = -self.width % 8
        return (self.value << padding).to_bytes((self.width + padding) // 8, "big")


class BitReader:
    def __init__(self, data):
        self.value = int.from_bytes(data, "big")
        self.remaining = 8 * len(data)

    def read(self, width):
        if width > self.remaining:
            raise ValueError("truncated bitstream")
        self.remaining -= width
        return (self.value >> self.remaining) & ((1 << width) - 1)

    def finish(self):
        if self.remaining >= 8 or self.read(self.remaining):
            raise ValueError("invalid frame padding")


def encode(formula, assignments, mode):
    size = len(formula.variables)
    header = bytearray(HEADER.pack(MAGIC, mode, size, len(formula.clauses), len(assignments)))
    for clause in formula.clauses:
        header.append(len(clause))
        header.extend(literal & 255 for literal in clause)

    selection_start = perf_counter_ns()
    shared_position = None
    choices = (None,) * len(assignments)
    if mode == 1:
        shared_position = graph_choice(branch_scores(formula))
        choices = (shared_position,) * len(assignments)
    elif mode == 2:
        scores = branch_scores(formula)
        choices = tuple(min(scores, key=lambda v: scores[v][row[v - 1]]) for row in assignments)
    selection_ms = (perf_counter_ns() - selection_start) / 1e6

    writer = BitWriter()
    counter = Counter()
    index_width = (size - 1).bit_length()
    position_bits = value_bits = rank_bits = 0
    if shared_position is not None:
        writer.write(shared_position - 1, index_width)
        position_bits = index_width
    for assignment, chosen in zip(assignments, choices):
        value = assignment[chosen - 1] if chosen is not None else None
        if mode == 2:
            writer.write(chosen - 1, index_width)
            position_bits += index_width
        if chosen is not None:
            writer.write(value, 1)
            value_bits += 1
        residual = condition(formula, chosen, value)
        width = (counter.count(residual.clauses, residual.variables) - 1).bit_length()
        values = tuple(assignment[variable - 1] for variable in residual.variables)
        writer.write(rank(counter, residual.clauses, residual.variables, values), width)
        rank_bits += width

    return bytes(header) + writer.finish(), {
        "header_bytes": HEADER.size,
        "formula_bytes": len(header) - HEADER.size,
        "position_bits": position_bits,
        "value_bits": value_bits,
        "rank_bits": rank_bits,
        "padding_bits": -writer.width % 8,
        "selection_ms": round(selection_ms, 4),
        "selected_positions": dict(sorted(Histogram(choices).items())) if mode else {},
    }


def decode(encoded):
    if len(encoded) < HEADER.size:
        raise ValueError("truncated header")
    magic, mode, size, clause_count, row_count = HEADER.unpack_from(encoded)
    if magic != MAGIC or mode >= len(MODES) or not 1 <= size <= 127:
        raise ValueError("invalid header")
    clauses = []
    offset = HEADER.size
    for _ in range(clause_count):
        if offset == len(encoded):
            raise ValueError("truncated formula")
        width = encoded[offset]
        offset += 1
        literals = encoded[offset:offset + width]
        clause = tuple(value if value < 128 else value - 256 for value in literals)
        if len(clause) != width or any(not 1 <= abs(lit) <= size for lit in clause):
            raise ValueError("invalid clause")
        clauses.append(clause)
        offset += width

    formula = Formula(tuple(range(1, size + 1)), tuple(clauses))
    reader = BitReader(encoded[offset:])
    counter = Counter()
    index_width = (size - 1).bit_length()
    shared_position = reader.read(index_width) + 1 if mode == 1 else None
    restored = []
    for _ in range(row_count):
        chosen = reader.read(index_width) + 1 if mode == 2 else shared_position
        if chosen is not None and chosen > size:
            raise ValueError("invalid revealed position")
        value = reader.read(1) if chosen is not None else None
        residual = condition(formula, chosen, value)
        models = counter.count(residual.clauses, residual.variables)
        if not models:
            raise ValueError("unsatisfiable residual")
        index = reader.read((models - 1).bit_length())
        values = unrank(counter, residual.clauses, residual.variables, index)
        if chosen is not None:
            values = values[:chosen - 1] + (value,) + values[chosen - 1:]
        restored.append(values)
    reader.finish()
    return tuple(restored), counter


def sample(formula, rng, count, prefix=()):
    residual = formula
    for variable, value in enumerate(prefix, 1):
        residual = condition(residual, variable, value)
    counter = Counter()
    models = counter.count(residual.clauses, residual.variables)
    return [prefix + unrank(counter, residual.clauses, residual.variables, rng.randrange(models))
            for _ in range(count)]


def fixtures():
    rng = random.Random(20261204)
    # Twenty grid vertices with seeded diagonals form the nontrivial counting core.
    edges = set()
    for row in range(4):
        for col in range(5):
            node = 1 + 5 * row + col
            if col < 4:
                edges.add((node, node + 1))
            if row < 3:
                edges.add((node, node + 5))
            if row < 3 and col < 4:
                edges.add((node, node + 6) if rng.getrandbits(1) else (node + 1, node + 5))
    core = tuple(sorted(edges))
    guarded = Formula(tuple(range(1, 23)), tuple((1, -2, a + 2, b + 2) for a, b in core))
    # Either x1=1 or x2=0 drops the core. Exercise all four branches evenly.
    mixed = [row for first in (0, 1) for second in (0, 1)
             for row in sample(guarded, rng, ROWS // 4, (first, second))]
    rng.shuffle(mixed)
    plain = Formula(tuple(range(1, 21)), core)
    return (
        ("guarded_balanced", guarded, tuple(mixed)),
        ("guarded_uniform", guarded, tuple(sample(guarded, rng, ROWS))),
        ("unguarded_grid", plain, tuple(sample(plain, rng, ROWS))),
    )


def benchmark():
    rng = random.Random(3)
    batches = []
    for name, formula, assignments in fixtures():
        for mode, policy in enumerate(MODES):
            frame, bill = encode(formula, assignments, mode)
            recovered, counter = decode(frame)
            assert recovered == assignments
            assert len(frame) * 8 == 8 * (bill["header_bytes"] + bill["formula_bytes"]) + sum(
                bill[field] for field in ("position_bits", "value_bits", "rank_bits", "padding_bits")
            )
            batches.append((frame, assignments, {
                "dataset": name, "strategy": policy, "variables": len(formula.variables),
                "clauses": len(formula.clauses), "assignments": len(assignments),
                "total_bytes": len(frame), **bill, "count_calls": counter.calls,
                "count_branches": counter.branches, "decode_samples_ms": [],
            }))

    order = list(range(len(batches)))
    for _ in range(REPEATS):
        rng.shuffle(order)
        for index in order:
            frame, assignments, result = batches[index]
            start = perf_counter_ns()
            recovered, _ = decode(frame)
            duration = (perf_counter_ns() - start) / 1e6
            assert recovered == assignments
            result["decode_samples_ms"].append(round(duration, 4))

    results = []
    for _, _, result in batches:
        timings = result["decode_samples_ms"]
        result["median_decode_ms"] = round(median(timings), 4)
        results.append(result)
    return {"cpu": subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip(),
            "python": platform.python_version(), "timed_decodes_per_frame": REPEATS, "results": results}


if __name__ == "__main__":
    print(json.dumps(benchmark(), indent=2))
