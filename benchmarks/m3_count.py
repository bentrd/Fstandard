"""Exact model counting and lexicographic ranks for small Boolean CNFs."""

from collections import defaultdict
from math import prod


Clause = tuple[int, ...]
CNF = tuple[Clause, ...]


def restrict(clauses: CNF, literal: int) -> CNF:
    """Set a signed literal true, dropping satisfied clauses and false literals."""
    if literal == 0:
        raise ValueError("a literal must be nonzero")
    return tuple(
        tuple(term for term in clause if term != -literal)
        for clause in clauses
        if literal not in clause
    )


def _normalize(clauses: CNF, free: tuple[int, ...]) -> CNF:
    variables = set(free)
    if len(variables) != len(free) or any(variable <= 0 for variable in free):
        raise ValueError("free variables must be distinct positive IDs")

    normalized = []
    for clause in clauses:
        terms = set(clause)
        if any(abs(term) not in variables for term in terms):
            raise ValueError("a literal refers to an unavailable variable")
        if all(-term not in terms for term in terms):
            normalized.append(tuple(sorted(terms)))
    return tuple(normalized)


class Counter:
    """Count with a cache shared by the queries for one encoding or decoding."""

    def __init__(self) -> None:
        self.calls = 0
        self.cache_hits = 0
        self.branches = 0
        self.unit_propagations = 0
        self.component_splits = 0
        self._cache: dict[CNF, tuple[int, int]] = {}

    def count(self, clauses: CNF, free: tuple[int, ...]) -> int:
        """Count assignments of all free variables, including unused variables."""
        return self._count(_normalize(clauses, free), len(free))

    def _count(self, clauses: CNF, remaining: int) -> int:
        # Cache the count for the variables in the clauses. Unused free variables
        # double the count independently and need not be part of the cache key.
        clauses = tuple(sorted(set(clauses)))
        self.calls += 1
        cached = self._cache.get(clauses)
        if cached is not None:
            self.cache_hits += 1
            models, active = cached
            return models << (remaining - active)

        incidence = defaultdict(list)
        for index, clause in enumerate(clauses):
            for literal in clause:
                incidence[abs(literal)].append(index)
        models = self._count_active(clauses, incidence)
        self._cache[clauses] = models, len(incidence)
        return models << (remaining - len(incidence))

    def _count_active(self, clauses: CNF, incidence: dict[int, list[int]]) -> int:
        if not clauses:
            return 1
        if not clauses[0]:
            return 0

        unit = next((clause[0] for clause in clauses if len(clause) == 1), None)
        if unit is not None:
            self.unit_propagations += 1
            return self._count(restrict(clauses, unit), len(incidence) - 1)

        components = self._components(clauses, incidence)
        if len(components) > 1:
            self.component_splits += 1
            return prod(self._count(group, size) for group, size in components)

        variable = min(incidence, key=lambda term: (-len(incidence[term]), term))
        self.branches += 1
        return (
            self._count(restrict(clauses, -variable), len(incidence) - 1)
            + self._count(restrict(clauses, variable), len(incidence) - 1)
        )

    @staticmethod
    def _components(
        clauses: CNF, incidence: dict[int, list[int]]
    ) -> list[tuple[CNF, int]]:
        components = []
        visited: set[int] = set()
        for index in range(len(clauses)):
            if index in visited:
                continue
            stack = [index]
            visited.add(index)
            group = []
            variables: set[int] = set()
            while stack:
                clause = clauses[stack.pop()]
                group.append(clause)
                for literal in clause:
                    variable = abs(literal)
                    if variable in variables:
                        continue
                    variables.add(variable)
                    for neighbor in incidence[variable]:
                        if neighbor not in visited:
                            visited.add(neighbor)
                            stack.append(neighbor)
            components.append((tuple(group), len(variables)))
        return components


def rank(
    counter: Counter, clauses: CNF, free: tuple[int, ...], values: tuple[int, ...]
) -> int:
    """Rank the given satisfying bits in the supplied free-variable order."""
    if len(values) != len(free) or any(value not in (0, 1) for value in values):
        raise ValueError("expected one bit per free variable")

    clauses = _normalize(clauses, free)
    index = 0
    for position, (variable, value) in enumerate(zip(free, values)):
        zero_branch = restrict(clauses, -variable)
        if value:
            index += counter._count(zero_branch, len(free) - position - 1)
            clauses = restrict(clauses, variable)
        else:
            clauses = zero_branch
    if clauses:
        raise ValueError("assignment does not satisfy the formula")
    return index


def unrank(
    counter: Counter, clauses: CNF, free: tuple[int, ...], index: int
) -> tuple[int, ...]:
    """Recover satisfying bits in the supplied free-variable order."""
    if index < 0:
        raise ValueError("model rank must be nonnegative")

    clauses = _normalize(clauses, free)
    values = []
    for position, variable in enumerate(free):
        zero_branch = restrict(clauses, -variable)
        zero_count = counter._count(zero_branch, len(free) - position - 1)
        if index < zero_count:
            values.append(0)
            clauses = zero_branch
        else:
            values.append(1)
            index -= zero_count
            clauses = restrict(clauses, variable)
    if index or clauses:
        raise ValueError("model rank out of range")
    return tuple(values)
