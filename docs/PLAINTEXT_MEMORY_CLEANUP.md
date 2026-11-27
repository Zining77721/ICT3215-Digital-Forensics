# NothingThere v0.9.2 plaintext memory cleanup

This build reduces plaintext remnants after editing an HPA text file. It does
not guarantee that a memory dump cannot recover the text.

## What is overwritten

- Text decoding and encoding strings, save drafts, and GUI task input/output
  strings use a wiping allocator. It calls `SecureZeroMemory` over the allocation
  before freeing it, including old allocations replaced during growth.
- Short sensitive strings also use allocated storage, avoiding a plaintext copy
  in ordinary string inline storage. Clearing a sensitive string erases its
  retained capacity, including tails left by shortening it.
- The raw editor response is cleared after decoding. The decoded document copy
  is cleared after populating the Windows editor.
- When the editor is destroyed after Save or Close, its active native text
  buffer is detached, overwritten, and freed. This also applies when the parent
  window destroys the editor. Windows discards the editor's undo history when
  its buffer is replaced; that is not a verified overwrite of private undo memory.
- Backend file-content buffers, decrypted text, drafts, and staging copies use
  the wiping allocator. Stack buffers carrying pipe or sector data are cleared
  at scope exit. The CLI's standard input/output buffering is disabled, and
  import/export file streams request unbuffered operation.
- The GUI retains the password during an open session for subsequent file operations. It clears its password state after successful closure and on unlock refusal or lockout. Closing the text editor alone does not close the vault.

Cleanup is tied to each buffer's lifetime, rather than waiting until the entire
application exits. A failed save keeps the draft in the open editor so it can be
retried; the operation's temporary buffers are still released through cleanup.
If native editor-buffer cleanup fails, a content-free diagnostic is written to
the GUI audit log.

## Limits

Plaintext must exist while the file is displayed, edited, or saved. A live dump
with sufficient access can capture it. A previous dump cannot be erased by
subsequent cleanup. Force-killing the process, crashes, and power loss can bypass
normal cleanup.

This is not a whole-process memory sweep. Windows/private control allocations,
previous native edit-buffer reallocations, undo/rendering copies, clipboard and
clipboard history, paging/hibernation, and previously written dump files are not
covered by a comprehensive erasure guarantee. Copies in PowerShell or archive
libraries are also outside this cleanup implementation. Source files and copies
explicitly exported by the user are not erased.

## Verification

The GUI tests observe wiped allocations immediately before deallocation, while
they are still valid to read. They cover string growth, shortened-string tails,
short strings, vector growth, task lifetimes, and the detached native editor
buffer. The default build script compiles the GUI test without an explicit `/O2` flag. Document a separate optimized build and its result when reporting optimized-build coverage. Existing tests
check Unicode/BOM/line-ending preservation, editing, encrypted storage, recovery,
and concealment states.

To compare process dumps, use an ordinary test file with a unique marker in its contents. Capture the same GUI process with the editor open and after closing only the editor. Confirm the marker is present in the first dump and search the entire second dump with the same encoding and scope. Record the build, encoding and match counts. Never use an armed entry for an editor test.

These tests demonstrate zeroing of the buffers under test. They are not evidence
that every plaintext copy is absent from a complete process or physical-memory
dump.
