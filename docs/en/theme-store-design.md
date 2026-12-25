# Theme Store Design

> Language: [简体中文](../theme-store-design.md) | **English**

Status: Phase 1 is implemented and host-verified, while Phases 2 and 3 are proposed extensions. This design builds on the signed appearance pipeline in [Device Appearance Customization](appearance-customization.md). Read that document first.

Goal: provide a standalone **Themes** app that displays active appearance status, switches local color presets, and later browses and installs themes from a server-hosted store. Every store theme still arrives as a per-device signed appearance deployment. The store adds catalog discovery and device-initiated install requests without introducing a second trust root or download pipeline.

## Non-Goals

- Third-party publishers: the device pins a single publisher public key used across all store entries.
- Payments, user accounts, ratings, or public download counters.
- Offline historical theme switching: switching packages always requests a fresh signed deployment.
- Custom fonts, scripts, or executable code inside packages: firmware parses no external fonts and runs no script engine.
- Relaxing physical-touch publisher approval: moving the trust page into Themes preserves every hardware-touch check.

## Current Baseline

| Area | Current state (Phase 1 on `main`) | Source location |
| --- | --- | --- |
| Settings entry | Settings main page exposes a **Themes** row (gated by `RODAKOS_SETTINGS_THEMES`) opening Themes | `rodakos_modules/rodakos_apps/apps/settings/settings_main_page.cc` |
| Preset primaries | Centralized in `rodakos_theme_preset_primary()` and `SelectLocalThemePreset()` | `rodakos_modules/rodakos_ui/phone_ui/theme_presets.h`, `rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc`, `rodakos_modules/rodakos_ui/phone_ui/rodakos_theme.cc` |
| Package theme | `rodak-appearance-v1` carries one preset name plus one primary color across four valid preset names | `rodakos_modules/rodak_appearance/rodak_appearance.cc` (`IsAppearancePreset`) |
| Wallpaper | Loaded exclusively from a verified signed package at boot | `main/main.cc` (`SetWallpaper`) |
| Package status | `AppearanceService` reports shadow status/progress and exposes lock-copied `GetStatusSnapshot()` | `rodakos_modules/rodakos_ui/phone_os/appearance_service.cc`, `components/rodakos_cloud/phone_os/appearance_status.h` |
| Publisher trust | Hosted inside Themes as a second page enforcing physical-touch-only approval | `rodakos_modules/rodakos_apps/apps/themes/themes_app.cc` |
| Stage A gating | `appearance` splits from light `ui` in `rodakos_ui`, compiling Themes only when `RODAKOS_APP_HAS_APPEARANCE=1` | `rodakos_modules/rodakos_ui/CMakeLists.txt`, `rodakos_modules/rodakos_apps/apps/app_features.h` |
| Server data split | `appearance_releases` are device-independent, while `appearance_deployments` are per-device, signed, and revisioned | Server appearance catalog and per-device deployment tables |
| SD card slots | Two package slots `a` and `b` for active and pending/previous packages | `/rodakos/appearance/` |

Separating immutable releases from per-device deployments enables the store directly. Each store listing references one release, and requesting an install allocates a per-device deployment via `createDeployment`—reusing existing manifest signing, revision monotonicity, supersession, download, boot-trial, and boot-confirmation logic unchanged.

## Decisions

1. **Standalone app (`themes`)**: Themes owns preset chips, package status, and publisher trust. Settings replaces its old swatch card and "Appearance & Trust" subpage with a single navigation row, and Home appends `themes` automatically via registry reconciliation.
2. **Single publisher**: Store listings expose server-curated releases only. Unlisted releases remain pushable from the desktop UI without appearing in the on-device store.
3. **Device requests installs, server allocates deployments**: The device never picks a revision. Install responses return the exact five-field desired object delivered over MQTT and pass it to `ApplyDesiredJson`. Duplicate MQTT deliveries for that revision become no-ops (`revision == latest_revision_`).
4. **Pinned HTTPS transport required**: Catalog JSON and thumbnails carry no separate signatures and rely on the pinned HTTPS server origin, keeping the store tab hidden in legacy unpinned HTTP mode.
5. **Installing is not a trust grant**: Every package still verifies against the already pinned publisher key. Remote-control sessions may browse and install themes, while publisher key approval stays restricted to physical touch.
6. **Last action wins for colors**: Selecting a local preset overrides package colors immediately, while adopting a newer deployment clears that local override.
7. **Formal adoption stays at boot**: Phase 3 adds a RAM-only live preview without bypassing boot trial and boot confirmation (see [Live Preview](#live-preview)).

## Phases

| Phase | Scope | Scope boundary | Persistent-format change | Prerequisites |
| --- | --- | --- | --- | --- |
| 1. Themes app | Active summary, local presets, package status, publisher trust subpage | RodakOS | None | — |
| 2. Store MVP | Catalog pagination, thumbnails, install request, restore built-in | RodakOS + server | Disposable SD thumbnail cache | Pinned HTTPS route and [#29](https://github.com/rymcu/rodakos/issues/29) power-cut rows |
| 3. Theme v2 | Full color tokens, RAM live preview, content-addressed package reuse | RodakOS + server | `rodak-appearance-v2`, SD package library | Phase 2 hardware evidence |

### Precedence

| User action | UI colors | Wallpaper and boot animation | Persisted state |
| --- | --- | --- | --- |
| Pick a preset in Themes | Updates immediately | Unchanged | Local override in NVS `appearance/state` |
| Install from store | Next boot (Phase 3: live preview) | Next boot | New deployment clearing local override on adoption |
| Restore built-in | Built-in dark on next boot | Removed on next boot | Built-in deployment clearing local override |
| Push from desktop UI | Same as store install | Same as store install | Same as store install |

## Phase 1: Themes App

Status: implemented in source and host-verified on 2026-10-16 (see [Phase 1 Verification](#phase-1-verification)).

### Device Changes

- `rodakos_modules/rodakos_apps/apps/themes/` implements `ThemesApp`, registered via `RegisterThemesApp` (`RODAKOS_APP_THEMES` in `rodakos_modules/rodakos_apps/apps/built_in_apps.cc`) with ID `themes`, category `kSystem`, tint `kWarm`, and ASCII/localized launch aliases (`theme`, `appearance`, `wallpaper`).
- `ICON_PALETTE` (`ion:color-palette-outline`) compiles into both 20 px and 30 px icon fonts via `tools/generate_icon_fonts.py` (see [Icon Glyphs](icon-visual-refresh.md#icon-glyphs)).
- `AppearanceService::GetStatusSnapshot()` copies `AppearanceStatusSnapshot` (`components/rodakos_cloud/phone_os/appearance_status.h`) under the service mutex with zero NVS or SD I/O, exposing status, progress, error code, fallback reason, active/pending revisions, local-color flag, and pinned-key flag.
- `rodakos_modules/rodakos_ui/phone_ui/theme_presets.h` and `rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc` centralize `rodakos_theme_preset_primary()` and `SelectLocalThemePreset()`, persisting `SetLocalTheme` before mutating runtime colors and scheduling `RefreshTheme`.
- Settings main page exposes a single **Themes** row (`RODAKOS_SETTINGS_THEMES`). Publisher trust lives on Themes' second page: press events record the displayed `keyId` only when `PhoneUi::IsPhysicalInput()` is true. Release approves only that exact still-displayed `keyId`, rejecting remote pointer, serial, and synthetic clicks.

### Layout (320 × 240)

```text
+--------------------------------------+
| <-            Themes              H  |  header
+--------------------------------------+
| +---------+ Colors: Local / Package  |  112 x 84 preview card
| | preview | Pkg r4 -> r5 / Built-in  |  revisions
| +---------+ Reboot to apply          |  status (up to 2 lines)
| [*] Colors      [L] [D] [B] [G]      |  preset chips
| [#] Publisher: Trusted             > |  opens trust subpage
+--------------------------------------+
```

The preview card stretches the shared `PhoneUi` wallpaper descriptor via `LV_IMAGE_ALIGN_STRETCH` with zero pixel allocations. Over it, the card draws a mini status bar, three icon tiles, a primary button, and sample text. Active local presets draw a `text_primary` selection ring around their swatch, whereas package-driven colors draw no ring.

The publisher trust subpage displays setup guidance, the 32-hex-digit key fingerprint grouped in blocks of four, trust state, error codes, and the **Load / Refresh** plus **Fingerprint Matches, Confirm Trust** buttons. Header Back and system Back return to the main Themes page first, and a second Back returns to Home (or Settings when launched from Settings). Theme rebuilds preserve the active subpage.

### Status Strings

| `status` | Localized UI meaning |
| --- | --- |
| `idle`, `applied` | Applied |
| `awaiting_trust` | Publisher approval required |
| `waiting_device` | Waiting for download (or Waiting for retry: `error`) |
| `deferred_busy` | Device busy, download deferred |
| `downloading` | Downloading `N%` |
| `pending_reboot` | Takes effect after reboot (primary accent color) |
| `failed` | Failed: `error` (warning color) |
| `fallback` | Rolled back: `fallbackReason` (warning color) |
| `superseded` | Superseded by newer revision |

Visible pages poll `GetStatusSnapshot()` every 750 ms, pausing the timer and hiding the root on `OnPause` and refreshing immediately on `OnResume`.

### Phase 1 Verification

`tests/themes_ui` compiles production `ThemesApp`, `theme_presets`, `PhoneUi`, theme widgets, and production fonts (Montserrat, Ionicons, PuHui) on LVGL 9.3 against service and navigation fakes. Its 20 cases verify every status string, preset primaries, local vs. package color states, timer pause/resume, failed saves, light-theme rebuilds, swatch selection rings, error-code card bounds, physical-touch trust approval, and remote/synthetic/key-swap rejection. Hardware placement, GT911 touch approval, and live download progress remain device gates.

## Phase 2: Store MVP

### Server Listing Table

A dedicated table decouples store listing metadata from immutable appearance releases:

```sql
CREATE TABLE appearance_store_listings (
  id TEXT PRIMARY KEY,              -- lst_<uuid>
  release_id TEXT NOT NULL UNIQUE,
  title TEXT NOT NULL,
  author TEXT NOT NULL,
  summary TEXT NOT NULL,
  product_key TEXT NOT NULL,        -- rymcu-bigsmart
  schema_version INTEGER NOT NULL,
  thumbnail_sha256 TEXT NOT NULL,
  sort_order INTEGER NOT NULL,
  listed INTEGER NOT NULL,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  FOREIGN KEY (release_id) REFERENCES appearance_releases(id)
);
```

When an operator lists a release, the server renders a `192 × 144` baseline JPEG thumbnail (wallpaper plus palette strip). It verifies size limits and non-progressive baseline encoding, and rejects text outside the published firmware glyph subset.

### Device HTTP Endpoints

All store endpoints require device token auth, the `{ code, message, data }` envelope, fixed paths on the pinned HTTPS origin, and zero redirects.

**`GET /api/v1/aiot/appearance/store/listings?cursor=<opaque>&limit=<1..8>`**

Returns listed releases matching the device's product key and reported capabilities (`schemaVersion`, `maxPackageBytes`, `maxUnits`, `maxDurationMs`) within the 8 KiB JSON ceiling:

```json
{
  "items": [
    {
      "listingId": "lst_…",
      "releaseId": "…",
      "title": "Ocean",
      "author": "RYMCU",
      "summary": "Deep ocean blue palette and ripple boot animation",
      "packageSize": 312345,
      "schemaVersion": 1,
      "thumbnailSha256": "…",
      "updatedAt": "2026-10-16T08:00:00Z"
    }
  ],
  "nextCursor": "…"
}
```

Firmware caps `title` and `author` at 32 code points and `summary` at 120 code points, rejecting invalid UTF-8 or unknown JSON keys.

**`GET /api/v1/aiot/appearance/store/listings/:listingId/thumbnail`**

Returns a `192 × 144` baseline JPEG up to 24 KiB (`esp_new_jpeg` rejects progressive JPEGs). Firmware streams chunks to SD cache and verifies `thumbnailSha256` before decoding, unlinking mismatches immediately.

**`POST /api/v1/aiot/appearance/store/installs`**

```json
{ "releaseId": "…" }
```

Passing `{ "mode": "builtin" }` restores built-in appearance. The server verifies product eligibility and capabilities, returning any non-terminal deployment targeting that release idempotently. Otherwise it calls `createDeployment`, rate-limited to one new deployment per device per 10 s (HTTP `429`). Response `data` matches the five-field desired shadow object (`deploymentId`, `releaseId`, `revision`, `mode`, `keyId`).

### Device Client and Store Layout

- `ThemeStoreService` in `rodakos_modules/rodakos_ui/phone_os/` (gated by Stage A `appearance`, exposed on `PhoneServices` in `rodakos_modules/rodakos_ui/phone_os/phone_services.h`) runs one worker task. That worker yields whenever `AppearanceService::IsBusy()` or OTA, voice, recording, or WebRTC streams are active.
- Install responses pass directly into `AppearanceService::ApplyDesiredJson` so the existing worker downloads, verifies, and stages `pending_reboot`.
- Disposable thumbnails cache under `/rodakos/appearance/store-cache/<listingId>.jpg` (capped at 64 files and 1 MiB, oldest-mtime eviction).
- The store grid renders `3 × 2` thumbnails (`96 × 72` via `ImageLibrary::LoadThumbnail`) for the visible page only. The detail view shows the `192 × 144` preview, metadata, and one state button (**Install**, **Downloading N%**, **Takes effect after reboot**, or **Active**).

## Phase 3: Theme v2 and Package Reuse

### Schema `rodak-appearance-v2`

`rodak-appearance-v2` expands `theme` to a full token set: `base` (`dark` or `light`) plus every 24-bit RGB `rodakos_theme_t` token and `iconPalette[8]`. The server enforces `>= 4.5:1` contrast for `textPrimary` against `bgPrimary` and `bgSecondary` at compile time, while firmware validates bounds and applies `rodakos_theme_set_custom`. Firmware decoding v2 advertises `capabilities.schemaVersion: 2` while retaining v1 support, and OTA rollbacks to v1 firmware fall back cleanly to the prior valid slot or built-in theme.

### Live Preview

Once a v2 package reaches `pending_reboot`, Themes exposes **Preview Now**. Firmware re-verifies the staged SD package's SHA-256 and frees the active wallpaper before decoding the new 153,600 B wallpaper. Peak RAM stays capped at one wallpaper while firmware applies custom color tokens and calls `RefreshTheme`. Live preview stays RAM-only while NVS keeps `pending_reboot` for formal next-boot trial confirmation.

### Package Reuse

A content-addressed library under `/rodakos/appearance/library/<packageSha256>.rap` caches up to eight verified packages (4 MiB cap). Re-selecting a cached theme still obtains a new signed deployment and skips HTTP download when size and `packageSha256` match. Slots `a` and `b` link to library files once dedicated SD power-cut rows pass.

## Budgets

| Resource | Limit |
| --- | --- |
| Listing page JSON | `<= 8 KiB` and `<= 8` items per page |
| Thumbnail download | `<= 24 KiB` baseline JPEG streamed via 4 KiB buffer |
| Visible grid thumbnails | `6 × 96 × 72 × 2 = 82,944 B` PSRAM (visible page only) |
| Detail preview image | `192 × 144 × 2 = 55,296 B` PSRAM (grid images freed first) |
| SD thumbnail cache | `<= 64` files and `<= 1 MiB` |
| Phase 3 live preview | Single wallpaper (`153,600 B`), freeing old buffer before decode |
| Phase 3 package library | `<= 8` packages and `<= 4 MiB` on SD |

Concurrency relies on the busy gate pausing store requests during Camera, Display, Voice, Recorder, or OTA activity.

## Security Notes

- Manifests, packages, and revision anti-rollback keep existing RSA-2048 / SHA-256 verification with zero new key formats.
- Listings and thumbnails load exclusively over pinned HTTPS, verifying `thumbnailSha256`, byte caps, and baseline JPEG headers before decode.
- The install endpoint accepts listed releases only under a 10 s per-device rate limit, confining a compromised device token to installing official listed themes on that device alone.
- Remote control may browse and install themes, whereas publisher key approval requires physical GT911 touch.

## Verification Plan

Host suites:

- `tests/appearance`: status snapshots, idempotent install handoff with duplicate MQTT desired patches, listing JSON bounds, thumbnail hash mismatches, and cache eviction.
- `tests/themes_ui`: localized status strings, preset switching, mid-request back navigation, and grid thumbnail release.
- Server suites: product and capability filtering, unlisted rejection, idempotent retries, 10 s rate limiting, supersession, and built-in restore.

Hardware checks:

- End-to-end browse, install, and post-reboot `applied` confirmation with and without an SD card.
- Store install deferral (`deferred_busy`) and automatic resume across an active Camera stream.
- Remote-control install pass paired with physical-touch-only publisher trust enforcement.
- Power-cut matrix rows during download, slot rename, and NVS commit under [#29](https://github.com/rymcu/rodakos/issues/29).

## Open Questions

- Whether Themes should expose a **Reboot Now** button on `pending_reboot`, sharing OTA's busy gate so active recording, voice sessions, or OTA writes are never interrupted.
- Whether the server should track active per-release device counts by adding `activeReleaseId` to the reported shadow.
