# Filesystem-QNX6

[v0.1.0 runtime release](https://github.com/Infiltrator-Projects/Filesystem-QNX6/releases/tag/v0.1.0) is published with the amd64 DEB and native RUN. Published release scope is distinct from subsequent main-branch changes and further qualification.

## 1. Purpose and format scope

QNX 6 Power-Safe filesystem, distinct from QNX4. This repository is the designated independent implementation home for InfiltratorOS. **Independent native read-only Common V2 development provider; the ordinary Power-Safe little-/big-endian layouts and Audi MMI layout are modes of this single provider.**

## 2. On-disk architecture and invariants

Superblock selection, byte order, snapshot consistency, inode trees, block mapping and checksums determine the readable state. Do not mix roots from conflicting generations or assume both superblocks describe the same snapshot. The current native reader implements a bounded subset of these invariants; full mutation and recovery are not yet implemented.

## 3. Common V2 implementation and capabilities

The native engine in [qnx6.c](native/filesystems/qnx6/qnx6.c) selects matching CRC-verified superblock pairs by committed serial and validates native inode and long-name trees. Its descriptor exports CORE probe, mount/unmount, stat, list and read; VOLUME query; and METADATA mode and readlink. It advertises hosted and freestanding profiles, using bounded partition-relative host I/O. There is no write, format, allocation-map, repair or defragmentation callback. Consumers must negotiate actual operation masks.

## 4. Integrity, mutation, allocation and recovery

Mutation, formatting, check/repair and DEFRAG map/plan/execute/verify/recover require format-specific allocation and ordering invariants, exclusive writable host access and demonstrated interruption recovery. Until qualified, reject them before writing. Preserve native disk semantics and do not add a kernel or FUSE fallback as an alternative filesystem authority.

## 5. Build, installation and release

With the CI-pinned Common headers available, `make carrier` produces the hosted carrier with embedded freestanding ELF, and `make check` exercises both profiles. The intended installation is `/System/Filesystems/QNX6.so` and `/System/Resources/Documentation/Filesystem-QNX6.pdf`. The release policy is a portable amd64 DEB and CPU-native source-first RUN plus GitHub's automatic source archive. The presence of development build targets is not proof of a published runtime package.

## 6. Qualification and limitations

Hosted and firmware reader and sanitizer qualification was recorded in [run 45947389041](https://github.com/Infiltrator-Projects/Filesystem-QNX6/actions/runs/45947389041), using byte-authored fixtures, not independent historical media. Real-media exchange, physical BOOT, bitmap ownership reconciliation, sparse semantics, writable transactions and production release qualification remain outstanding; see the migration record.

## 7. Technical references and provenance

- [Technical reference (PDF)](docs/QNX6.pdf) — original-format technical reference as one integrated manual and [PDF stream source](docs/QNX6.pdfstreams); not an operational manual.

- [Pinned central source baseline](https://github.com/Infiltrator-Projects/Filesystems/tree/101026021d9088d80b7f0f472d9061f0e2c688a3/native/filesystems/qnx6)
- [Native design](native/filesystems/qnx6/DESIGN.md)
- [Migration and qualification plan](MIGRATION_STATUS.md)
- [Original-format reference source](docs/QNX6.pdfstreams) and [PDF](docs/QNX6.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

Preserve inherited notices and licences on source extraction; new project-authored code uses GPL-3.0-or-later. The [technical reference](docs/QNX6-TECHNICAL-REFERENCE.md) expands original-format research. Production installation and release evidence must be checked separately. Central code or test results are not evidence of an independent provider.
