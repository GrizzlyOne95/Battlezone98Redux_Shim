# Campaign Reimagined mission 6 rocket films with the new Mars rocket

- **Result:** Pass. The launch film passed 28 checks and the orbit film 18, on both clients: rocket present and climbing, all eight engine bells lit, camera released, every actor and effect removed. The new rocket's flames sit on its bells on the host.
- **Setup:** two co-op clients on private install copies, muted, isolated Campaign Reimagined content from its pull request branch. DLL SHA-256 `EB9566A1109F` on the GOG install. Two launch runs stopped early because the test scripts did not wait for the dropship opening; the scripts are fixed in the same pull request. The launch film was also run once with the old rocket files for comparison.
- **Not covered:** DX9; single player; more than two clients. The rocket is built in the orbit film but is not in view in the pictures taken at 4 to 18 seconds.
- **PR, test mission:** Campaign Reimagined pull request 961, `misn06cr`

## Bugs

- **Open:** on the guest, the launch flames and light run ahead of the rocket, which is drawn late. The old rocket does the same. Campaign Reimagined, no issue filed yet.
- **Open:** the mission's sky and bloom wash out the launch picture. The old rocket's run looks the same. Campaign Reimagined, no issue filed yet.
