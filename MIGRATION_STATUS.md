# QNX6 Common V2 qualification

The [earlier reader](https://github.com/Infiltrator-Projects/Filesystem-QNX6/releases/tag/v0.1.0) covered standard volumes of both byte orders and Audi MMI. Those read paths remain available for compatible media with nested directories, long names, indirect data and symbolic links.

## Offline update profile

The writer accepts the standard little-endian 8 KiB boot area and 4 KiB block layout it formats. Each superblock points to a separate system half. The geometry uses the 32-bit block count. The two system halves contain independent inode and allocation trees. Directory and file pages use native direct or indirect pointers. The writer currently accepts short root names. Nested directory changes, writing long names, big-endian and MMI changes and arbitrary QNX-created layouts remain unsupported.

Before modification the driver checks both superblock identities, serials and geometry, independently walks the active inode table, and compares ownership with the bitmap and free count. New data and indirect blocks avoid both generations. It flushes data, the new bitmap, the new inode table and finally the higher-serial superblock. Recovery rebuilds an inconsistent inactive system half from a verified active snapshot. It refuses to promote stale data over corrupt active ownership.

## Evidence and limits

`make check` exercises both sector sizes, read-only denial, deletion, zero extension, regular and growth relocation, four flush failures per policy, repeated recovery and a damaged active bitmap. The media job checks the package with Defragmenter's 2 GiB image, 200 MiB corpus, deliberate byte corruption, allocation maps and fresh-process interruption tests. The pipeline requires both jobs before publishing.

Original QNX formatting and checking tools, physical power removal, torn superblocks, firmware boot and unrestricted interoperability have not been qualified. The installed PDF is the existing format reference.
