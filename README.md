# Filesystem-QNX6

## Offline engineering handbook

The [QNX6 Power-Safe handbook](docs/QNX6.pdf) explores **Alternating superblocks**. Its 35 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [9bf1467ff468](https://github.com/Infiltrator-Projects/Filesystem-QNX6/tree/9bf1467ff468bfe2feb783a63fb282d3b5fa807e). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/QNX6.pdf
cd study
unzip -q workshop.zip
sh run.sh
python3 construct.py empty
python3 construct.py example
cmp example.img specimen.img
```

The Python constructors use the recorded sector placements for this example. The separate compiled exercise calculates the layout through the formatter. Both work on new regular files without network access. See `START.txt` and `ORIGIN` in the attachment for prerequisites and source revisions.

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


[v0.1.0 runtime release](https://github.com/Infiltrator-Projects/Filesystem-QNX6/releases/tag/v0.1.0) is published with the amd64 DEB and native RUN. Published release scope is distinct from subsequent main-branch changes and further qualification.

## 1. Purpose and format scope

The driver reads standard little-endian, big-endian and Audi MMI Power-Safe volumes. Its offline writer supports the standard little-endian profile described below. QNX4 has its own provider.

## 2. On-disk architecture and invariants

Superblock selection, byte order, snapshot consistency, inode trees, block mapping and checksums determine the readable state. Do not mix roots from conflicting generations or assume both superblocks describe the same snapshot. The current native reader implements a bounded subset of these invariants; full mutation and recovery are not yet implemented.

## 3. Common V2 implementation and capabilities

The [native engine](native/filesystems/qnx6/qnx6.c) verifies the CRC of each superblock, selects the higher serial and follows the native inode and long-name trees. Common V2 exposes file reads, file extents, metadata, volume information and readlink. On the supported update profile it also exposes formatting, creation, writing, renaming, truncation, removal, allocation maps, checking, secondary-tree repair and relocation.

## 4. Integrity, mutation, allocation and recovery

The offline writer needs exclusive, durable access. It formats 4 KiB blocks with an inode table sized from the volume, one inode per 32 blocks rounded to a whole table page. Allocation accounts for both system halves, indirect pages and the previous snapshot. Existing single-page tables keep their original inode count. The writer handles root filenames up to 510 bytes, including indirect long-name trees, and rejects layouts whose ownership it cannot reconstruct. See [the migration record](MIGRATION_STATUS.md) for recovery behaviour and limitations.

## 5. Build, installation and release

With the pinned Libraries checkout available, `make check` builds and tests one freestanding `QNX6.so` for all three host profiles. The package installs the driver in `/System/Libraries/Filesystems` and the reference PDF in `/System/Resources/Manuals/Filesystems`.

## 6. Qualification and limitations

The [original reader checks](https://github.com/Infiltrator-Projects/Filesystem-QNX6/actions/runs/45947389041) and the [offline tests](tests/test_offline.c) use disposable media. CI also runs Defragmenter against the extracted DEB. Original QNX interchange, torn sectors and physical boot remain unverified.

## 7. Technical references and provenance

- [Technical reference (PDF)](docs/QNX6.pdf) — original-format technical reference as one integrated manual and [PDF stream source](docs/QNX6.pdfstreams); not an operational manual.

- [Pinned central source baseline](https://github.com/Infiltrator-Projects/Filesystems/tree/101026021d9088d80b7f0f472d9061f0e2c688a3/native/filesystems/qnx6)
- [Native design](native/filesystems/qnx6/DESIGN.md)
- [Migration and qualification plan](MIGRATION_STATUS.md)
- [Earlier compact edition drawing source](docs/QNX6.pdfstreams) and [PDF](docs/QNX6.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

Preserve inherited notices and licences on source extraction; new project-authored code uses GPL-3.0-or-later. The [technical reference](docs/QNX6-TECHNICAL-REFERENCE.md) expands original-format research. Production installation and release evidence must be checked separately. Central code or test results are not evidence of an independent provider.

## Common V2 formatting

The eight choices pair little-endian and big-endian Power-Safe layouts
at 4096, 512, 1024 and 2048 bytes per block, in that order. The default
remains little-endian with 4096-byte blocks. Select a block size at least
as large as the logical sector. The driver rejects incompatible geometry
before writing. Probing returns the byte order. Mounting reports the
allocation block size.
