# QNX6 Common V2 migration

Independent read-only development candidate: standard little/big-endian
and Audi MMI superblock layouts, paired CRC-verified superblocks,
committed serial selection, bounded direct/indirect pointer trees,
nested names and longname storage, native file reads, link metadata
and volume geometry. Hosted and freestanding AMD64 profiles are built
from the same provider source; the single hosted carrier contains the
qualified embedded firmware image.

Byte-authored fixtures exercise the above and malformed media, but
are not third-party images. Hosted and firmware profiles passed the
read-only and sanitizer qualification
(https://github.com/Infiltrator-Projects/Filesystem-QNX6/actions/runs/45947389041).
Independent
real-media comparison, native firmware boot, bitmap ownership
reconciliation, sparse semantics, writable transactions, formatting,
defragmentation are outstanding and not advertised. [Published v0.1.0](https://github.com/Infiltrator-Projects/Filesystem-QNX6/releases/tag/v0.1.0) contains the amd64 DEB and native RUN; further capability qualification remains separate.
