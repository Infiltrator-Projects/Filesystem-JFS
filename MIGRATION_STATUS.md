# JFS Common V2 migration

## Offline JFS support

This standalone Common V2 provider formats JFS v1 with 4096-byte blocks, native 512-byte accounting units, an inline log, two superblocks, primary and secondary aggregate inode tables and an ordinary fileset. Images range from 64 MiB to 2 GiB in 4096-byte increments. Use up to 20 regular root files with names of 1–63 printable ASCII bytes. Each file may occupy up to 64 MiB in at most 16 runs. The root can grow from inline slots to one 4096-byte external directory leaf. Foreign media continue to use the restricted JFS v1/v2 offline reader.

Writes require exclusive durable access. Create, write, truncate, rename, remove and relocation prepare a replacement inode extent before the fileset inode allocation group selects it. The native dirty state protects the switch. The module rebuilds the working and persistent allocation maps and buddy trees before marking the aggregate clean. Recovery is limited to transitions where the module can independently reconstruct both inode extents and prove that every affected allocation page matches one of those versions. The check rejects other changes. No additional on-disk record or private journal is used.

The [test workflow](https://github.com/Infiltrator-Projects/Filesystem-JFS/actions/runs/52211982904) uses jfsutils, disposable kernel mounts and the Defragmenter consumer. The host tests cover 512 and 4096 byte transfers, both relocation policies, five interruption points and inline-to-external directory growth. The production module contains only provider code and host callbacks. General log replay, broader directory trees, Unicode collation, arbitrary foreign writes, OS/2 interoperability and physical BOOT remain unqualified.

### Mounted volume lifetime

The provider copies the caller's size-versioned host descriptor and assigns each mount an opaque generation. An operation reserves its mount until its callback returns. A concurrent unmount or second operation on that mount returns `IFS_FS_BUSY`. Read-only mounts may coexist. Writable sessions require exclusive access. Unmount removes the generation before releasing native state, so a closed handle returns `IFS_FS_INVALID` even after a new mount reuses the same memory. The Common V2 regression holds a directory read inside a host I/O callback while a second thread queries and unmounts both volumes.
