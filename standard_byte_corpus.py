"""Verify and load the 11 files of the official Canterbury Corpus in memory."""

import tarfile
from collections.abc import Iterator
from hashlib import sha256
from io import BytesIO

from m2_font import run


CANTERBURY_URL = "https://corpus.canterbury.ac.nz/descriptions/"
CANTERBURY_ARCHIVE_URL = "https://corpus.canterbury.ac.nz/resources/cantrbry.tar.gz"
CANTERBURY_ARCHIVE_SHA256 = "f140e8a5b73d3f53198555a63bfb827889394a42f20825df33c810c3d5e3f8fb"

# Sizes match the corpus description. Digests pin the archive members' exact bytes.
_FILES = {
    "alice29.txt": (152089, "7467306ee0feed4971260f3c87421154a05be571d944e9cb021a5713700c38f0"),
    "asyoulik.txt": (125179, "eaa3526fe53859f34ecdf255712f9ecf0b2c903451d4755b2edaa2e2599cb0fc"),
    "cp.html": (24603, "e0cd21cef5b6c4069461e949be100080c3ce887de6f1dd8626c480528efaaf61"),
    "fields.c": (11150, "85d73e354cc50cec76cb5a50537cf8dc035f8cbb8480f9e1cbe2f7d6c23393c7"),
    "grammar.lsp": (3721, "1b0805dfc0ae706b35aac2bb4e15f02485efd24dda5dbd29de7b2f84d1a88c15"),
    "kennedy.xls": (1029744, "9af47239ca29dfe20e633f80bbbb9a4cc9783d0803d7b2b5626f42e4c3790420"),
    "lcet10.txt": (426754, "5314ba1dbb03f471df88bec6cd120a938ef60d0fd3511c5c1dce61bf7463245f"),
    "plrabn12.txt": (481861, "07e2e0b461af78c7c647cb53dab39de560198e16f799b4516eccf0fbd69f764c"),
    "ptt5": (513216, "0ec3a75089bb52342813496b17e51377bc9eba3cb519a444d67025354841d650"),
    "sum": (38240, "ee5733cd76ecc2f9d8ff156adc3c02a7a851051dcf43a2d56ff4ee4ff606bdb3"),
    "xargs.1": (4227, "c58aeb5d2d1e12751d47e7412b45784405fc30a5671b03d480fa05776e183619"),
}


def canterbury_files() -> Iterator[tuple[str, bytes]]:
    """Yield the published filenames and unchanged bytes in description order."""
    data = run(["curl", "-fsSL", "--retry", "1", "--max-time", "25", CANTERBURY_ARCHIVE_URL], b"")
    if sha256(data).hexdigest() != CANTERBURY_ARCHIVE_SHA256:
        raise ValueError("Canterbury Corpus archive SHA-256 did not match")

    with tarfile.open(fileobj=BytesIO(data), mode="r:gz") as archive:
        members = archive.getmembers()
        by_name = {member.name: member for member in members}
        if len(by_name) != len(members) or by_name.keys() != _FILES.keys():
            raise ValueError("Canterbury Corpus archive members did not match the official list")

        for name, (size, digest) in _FILES.items():
            member = by_name[name]
            if not member.isfile() or member.size != size:
                raise ValueError(f"unexpected Canterbury Corpus archive entry for {name}")
            entry = archive.extractfile(member)
            if entry is None:
                raise ValueError(f"could not read Canterbury Corpus member {name}")
            with entry:
                source = entry.read()
            if len(source) != size or sha256(source).hexdigest() != digest:
                raise ValueError(f"Canterbury Corpus file did not match the pinned bytes for {name}")
            yield name, source
