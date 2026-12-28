# Longer Load and Save lists

Setting: `[Features] SaveList = 1` (on by default, Options row "Save List" on the Gameplay page), read each time a screen opens. Kill switch: `OPENSHIM_DISABLE_SAVE_LIST=1`, read at launch.

It is on by default because the comparable shell screens (Database, Briefing Pages, Lobby Briefing) are, it changes nothing in play, and slots 1 to 10 look and work as before. It stays off in a network session.

Code: `src/patches/save_list.cpp`; rules and file-name checks: `include/save_list_policy.h`; tests: `tests/save_list_policy_tests.cpp`. The idea and first version come from OpenShim Extended by Psycho37089 (`d54fb0aa5`, `ead15e43f`, `ada0779a8`, `e1b79f22f`, `3da09a3dd`).

## Load Game

- Slots 1 to 10 keep their stock places. Every other `.sav` in the save folder follows: further slots by number, then other names by name. `^` and `v` (shown only when there is more than one page) move five rows.
- AutoSave and QuickSave keep their own rows below the ten and do not scroll.
- `game<N>.sav` rows run the stock slot loader. Other files use the route of the AutoSave button. A file name longer than 15 characters or with non-ASCII letters is listed but cannot be clicked: the engine copies the name into a 16-byte buffer without a bound.
- A slot row shows the title stored in the save. Other files show the file name first.

## Delete

Every filled row, AutoSave and QuickSave included, has a DELETE button.

1. The first click changes the button to CONFIRM?. The second click must come 0.4 to 5 seconds later, so a double click deletes nothing. A later click asks again.
2. The confirmation belongs to the file name, not to the row. Scrolling, another row's DELETE, loading, a list refresh or leaving the screen cancels it.
3. Only a bare `<name>.sav` is accepted: no path separator, colon, wildcard, `..`, control character or device name. Right before the delete the file must exist in the engine's own save folder under exactly that name, and be neither a folder nor a link.
4. The save goes to the Recycle Bin (Wine: the trash), then `<name>.sav.openshim-objectives`, `<name>.sav.openshim-rallies` and `<name>.label.txt`, each with the same check. Nothing else is touched. The shell call runs on its own thread and the game waits at most five seconds per file. If the shell is slower than that the button reads FAILED while the delete goes on, and no save is written to that name until it ends. If the Recycle Bin is off or cannot take the file, Windows deletes it for good.
5. Success means the file is gone from the folder. Otherwise the row stays and its button reads FAILED.

AutoSave writes a new `auto.sav` at its next interval. `AutoSaveBackups\` and the `.openshim.*` files of an interrupted save are not deleted; if such a copy exists, the AutoSave row can come back with that older save.

## Save Game

- `^` and `v` move through slots 1 to 100, five rows at a time. They do nothing while the Yes/No box or the overwrite question is open, because the stock code addresses the picked row by its position.
- Picking a row, Yes/No and the overwrite question are stock. The stock code decides "overwrite?" by comparing the row text with the localized word for empty, so a row reads EMPTY only when Windows reports the file as not found.
- New slots are ordinary `game11.sav` to `game100.sav`. With the setting off they stay on disk but the stock screens do not list them.

## Engine

Rows in `scripts/patches.json`: `SaveFolderPath`, `SaveSlotGame`, `SaveSlotDelete`, `LoadScreenLoadSlot`, the three `*Limit` compares (`cmp [ebp+8], 0Ah`, immediate raised to 100) and the three `SaveScreen*Call` sites, redirected so that the scroll position is added to the slot. A row that stands for no slot makes the redirected call fail instead of using another slot. If any row does not match, both screens stay stock.

## Live test

1. Load Game with a few saves: slots 1 to 10 in their old places, AutoSave and QuickSave rows present, a DELETE button on each filled row, none on empty ones. Load one of each.
2. DELETE, then CONFIRM?: the save is in the Recycle Bin with its side files and the row reads EMPTY. Restore it and load it.
3. Double-click DELETE: nothing is deleted. DELETE, wait 6 seconds, click: still CONFIRM?. DELETE, scroll away and back: DELETE again.
4. DELETE on one row, then on another: only the second reads CONFIRM?.
5. Save Game: `v` twice, save into slot 11, then load it from page 2 of Load Game. Save over it: the overwrite question appears.
6. Save Game: pick a row, then press `v`: the list does not move until No.
7. Save over slot 1 with the list scrolled to the top: only `game1.sav` changes.
8. Delete AutoSave and QuickSave, then a normal save from the pause menu during a mission.
9. A save held open by another program: the button reads FAILED and the file stays.
10. Exclusive fullscreen: Delete does not minimise the game.
11. `SaveList = 0` and the kill switch: both screens stock.
