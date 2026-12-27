# Remote building health (#1925)

- Setup: two local co-op clients, CR `misn03cr`, DX11, `coop-building-sync`
  scenario, both on a build of main plus this PR.
- Result: PASS. `[RemoteBuildingHealth] installed` on host and guest. On the
  guest, damaged host-owned buildings read current health = ratio x max
  (1050/1500 at 0.70, 18210/20000 at 0.91); before the fix they read full.
- Not covered: the guest Armory repair and host repair depot steps, OpenShim off
  on one side, Steam, Proton.
