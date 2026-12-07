# File Manager UI regression

This target compiles the production `FileManagerApp`, `PhoneAppHost`, `PhoneUi`,
theme and components against LVGL 9.3's real 320×240 in-memory display with the
production fonts (Montserrat → Ionicons → PuHui). FileService uses its production
interface with controlled mount/list/capacity/delete results; the image loader is a
fake returning owned LVGL descriptors or explicit failures. It does not test the image
decoder or physical SD card.

Free space comes from the shared SD probe slot (`main/apps/sd_probe_slot.h`), one 4 KiB
worker for all File Manager instances. `fakes/freertos/task.h` models it: a created task runs
at once (it outranks LVGL on its core) unless a case defers it, a parked task keeps its
stack until an external `vTaskDelete`, and that delete aborts unless the task is suspended
and its core has switched off the old SP. The slot's `portMUX_TYPE` is modelled as a spinlock
that faults when used before initialisation, nested, or held across task creation, deletion,
suspension, a state query or card I/O. The System suite includes the same model.

The fake FileService takes one lock in every call, like production's `io_mutex_`. A worker
waits for it; an LVGL-thread call that finds it held is counted (`lvgl_card_waits`) and fails
instead of hanging, so any page path that would block behind a slow probe is caught.

The 40 cases cover initial read failure versus empty folders, missing service and
card recovery, partial/stale-list rejection, missing child retry at the original
path and navigation back, errno classification, preview retry and image detachment,
invalid descriptors, service/card rechecks, repeated teardown/recreation, deferred
Home cancellation/deduplication and rejected async scheduling, ordinary file info,
the root free-space strip (drawn before and after a held probe, and when the probe
fails), subfolder titles, the full-screen preview with tap-to-hide chrome and its info
page, delete confirmation calling `DeleteFile` directly, a busy (`EBUSY`) file, no
delete under `/rodakos`, and back closing the dialog first. Fifteen capacity probe cases
cover a slot lock that needs no allocation, immediate reclaim of the parked 4 KiB stack on
the LVGL core, a worker that parks before its creation call returns, leaving and
re-entering on a slow card (the page returns at once, the stale sample is dropped and the
first screen appears once the old worker is reclaimed), a new instance at the
old address, leaving on a slow card without reopening, a published sample
that must not consume another instance's request, the outgoing page's teardown after the incoming page asked, a worker that has
published but not yet suspended, a reaper off the worker's core (the forked premature
delete prints an expected fake abort), failed reaper timer, task creation and restart,
preview and delete while a slow probe holds the card, a card-wait timer that cannot be
created, a worker holding the slot's critical section while the page leaves, and another
probe kind on the same FileService holding the card. Image destructors detect
release while still attached to an LVGL object. The suite writes `files-*.ppm`
screenshots for visual inspection.

```sh
cmake -S tests/file_manager_ui -B "$HOME/.cache/rodakos-file-manager-ui" \
  -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build "$HOME/.cache/rodakos-file-manager-ui" -j 6
ctest --test-dir "$HOME/.cache/rodakos-file-manager-ui" --output-on-failure -V
```

For a separate ASan/UBSan build add both C and C++ flags
`-fsanitize=address,undefined -fno-omit-frame-pointer`, then run with
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1`.
Directory and preview reads remain synchronous once the card is free; these checks do not
establish real OOM, physical touch, SD removal or persistence
through power loss. UI destruction waits for LVGL ownership before detaching images.
