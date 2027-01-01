# Filesystem-JFS

## Offline engineering handbook

The [JFS handbook](docs/JFS.pdf) explores **Filesets and extent trees**. Its 39 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [7ede726dae23](https://github.com/Infiltrator-Projects/Filesystem-JFS/tree/7ede726dae239f4f100cd8cb80cfa15b7ad0dc44). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/JFS.pdf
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
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, exact source revision, geometry, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


Read-only BOOT sessions can open a stable, clean image without requesting the writer’s exclusive lock. All updates still require exclusive access and durable writes. A shared read-only session does not coordinate with an external writer.

## Offline JFS support

This standalone Common V2 provider formats JFS v1 with 4096-byte blocks, native 512-byte accounting units, an inline log, two superblocks, primary and secondary aggregate inode tables and an ordinary fileset. Images range from 64 MiB to 2 GiB in 4096-byte increments. The current fileset uses the free inodes in its first inode extent (28 slots) and a shared directory leaf, with printable ASCII names up to 255 bytes. File size depends on volume capacity and the 16 inline extent records. Writes may use disjoint free regions. The root can grow from inline slots to one 4096-byte external directory leaf. The JFS v1/v2 offline reader also accepts a broader range of foreign media.

The Linux writer handles a clean v1 inline journal, one inode allocation group, and a complete inline root with regular files. It checks both superblocks, the journal state, each inode and the allocation maps before making changes. An indexed directory uses persistent entry numbers and 11-character head slots. Only inline index tables and inline extent lists are eligible. Staged updates use an unallocated four-block inode extent below block 128. An interrupted Linux checkpoint with dirty headers requires native recovery. The Linux writer does not replay the log or perform general repair.

Writes require exclusive durable access. Create, write, truncate, rename, remove and relocation prepare a replacement inode extent before the fileset inode allocation group selects it. The native dirty state protects the switch. The module rebuilds the working and persistent allocation maps and buddy trees before marking the aggregate clean. Recovery is limited to transitions where the module can independently reconstruct both inode extents and prove that every affected allocation page matches one of those versions. The check rejects other changes. No additional on-disk record or private journal is used.

The [test workflow](https://github.com/Infiltrator-Projects/Filesystem-JFS/actions/runs/52211982904) uses jfsutils, disposable kernel mounts and the Defragmenter consumer. The host tests cover 512 and 4096 byte transfers, both relocation policies, five interruption points and inline-to-external directory growth. The production module contains only provider code and host callbacks. General log replay, broader directory trees, Unicode collation, arbitrary foreign writes, OS/2 interoperability and physical BOOT remain unqualified.

[Manual](docs/JFS.pdf) · [Technical reference](docs/JFS-TECHNICAL-REFERENCE.md) · [Native design](native/filesystems/jfs/DESIGN.md) · [Migration status](MIGRATION_STATUS.md) · [Common V2](https://github.com/Infiltrator-Projects/Libraries)
