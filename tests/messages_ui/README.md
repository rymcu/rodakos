# Messages And Voice Caption UI Host Tests

Compiles production `MessagesApp`, `InboxModel`, `PhoneShell`, `VoiceOverlayModel`,
`VoiceCaptionTimeline`, `PhoneUi`, `phone_components`, `phone_fonts`, `rodakos_theme`, and the CJK /
Ionicons font subsets against LVGL 9.3's 320x240 test display.

## Scope

- Verifies Message Center filter bar and card bounding-box separation for long Chinese/ASCII titles,
  multi-line bodies, multi-day timestamps (`MM-DD HH:MM`), and duplicate `title == body` notices.
- Verifies Message Center detail page deduplication, todo actions, filter empty states, privacy
  cover during screen sharing, and header action button icon/routing transitions.
- Verifies `PhoneShell` multi-line voice caption rendering across 1..5 lines without mid-line
  vertical clipping, plus 5-line ellipsis fallback on non-standard oversized strings.
- Does not verify physical ST7789 panel contrast, GT911 touch responsiveness, or HTTPS/WSS transport.

## Run

```sh
cmake -S tests/messages_ui -B "$HOME/.cache/rodakos-messages-ui" -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build "$HOME/.cache/rodakos-messages-ui" -j 6
ctest --test-dir "$HOME/.cache/rodakos-messages-ui" --output-on-failure
```
