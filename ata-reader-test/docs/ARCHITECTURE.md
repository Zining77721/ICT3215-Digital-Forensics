# NothingThere architecture and implementation stages

The proposal divides naturally into four layers. Each higher layer must use the
validated interface below it instead of issuing arbitrary raw-disk requests.

```text
File Explorer-like GUI
        |
Custom HPA filesystem (files, directories, allocation, timestamps)
        |
HPA lifecycle service (plan, create, expose, conceal, destroy, recover)
        |
Windows disk/ATA transport (inventory, identity, SAT commands, raw sectors)
```

## Stage 1 — transport and read-only planner (implemented in v0.1)

- Physical-drive inventory and explicit disk-number selection.
- ATA IDENTIFY, HPA native-capacity query, and DCO query.
- Adapter comparison with success/failure evidence.
- Guarded disposable-drive ATA read/write verification.
- Non-system-drive check, partition-boundary inspection, and read-only HPA
  boundary calculation.
- GPT rejection until its backup header can be relocated and verified.

## Stage 2 — HPA lifecycle (experimental v0.2 path implemented)

Temporary legacy 28-bit HPA creation/restoration, bounded image transfer and
verified range zeroing are implemented. Persistent settings are intentionally
not enabled. The implementation currently:

1. require the disk to be USB, offline, non-system, and matched by ATA serial;
2. persist an operation journal containing native/current/planned boundaries;
3. re-runs equivalent planner checks immediately before changing capacity;
4. issue the appropriate `SET MAX` command for the drive's supported addressing
   mode;
5. power-cycle or rescan as required and independently re-query the boundary;
6. support an idempotent restore-to-native recovery operation; and
7. refuses GPT and partition overlap rather than resizing them.

The SSK result currently proves legacy 28-bit `READ NATIVE MAX`, not a 48-bit
`SET MAX` path. Stage 2 therefore begins with a disposable drive and temporary
settings only.

## Stage 3 — custom filesystem (image-backed v0.2 implemented)

The filesystem is developed first against a normal image file with a fixed
sector range. It currently uses:

- two versioned superblock copies with CRC-32 and sequence counters;
- an append-only operation journal;
- directory and file records addressed by normalized paths; and
- per-file CRC-32, bounds checking and verified import/export.

Every sector API takes a bounded HPA-relative block number. The disk layer must
reject integer overflow and any request outside `[HPA start, native end]`.
The image is transferred into the exact final disk range and verified
byte-for-byte before that range is concealed. Reclamation/compaction is a later
filesystem revision.

## Stage 4 — Windows GUI and orchestration (v0.2 implemented)

The native Win32 GUI calls the lifecycle and filesystem executables; it does not
hold raw disk handles itself. It provides hardware workflow controls, explicit
destructive confirmation dialogs, a file-list view, import/export and CRUD
controls, responsive background execution, full command output and an audit
log. Model, serial, capacity and HPA status remain sourced from the ATA backend
output so the GUI cannot substitute unverified values. External file access is
treated as an explicit export because it can leave copies and traces outside
the HPA.

## Safety and test evidence

Critical operations should emit structured logs containing timestamp, tool
version, disk model/serial, boundary values, command attempted, transport
status, ATA status/error registers where available, and verification result.
Never log concealed file contents.

The acceptance tests from the proposal map to:

- capacity before/create/expose/conceal/destroy;
- existing partition hash and filesystem checks before and after lifecycle
  operations;
- custom-filesystem CRUD, allocation, boundary, and persistence tests;
- controlled interruption during each lifecycle transition;
- USB disconnect and restart recovery; and
- verified zeroing of the whole hidden range before native capacity restoration.
