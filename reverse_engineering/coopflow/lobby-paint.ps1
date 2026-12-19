# Lobby hook (Run-BZRCoopMission.ps1 -LobbyHook) for the coop-paint scenario: the host picks a
# camo for every ship, the guest keeps stock. COOP_PAINT_GUEST=1 swaps them. OpenShim reads both
# when the mission starts.
# Test instances only; the scenario puts them back to stock.
$paintIni = 'C:\BZRCoop\instances\Instance{0}\Battlezone 98 Redux\openshim\openshim.ini'
if (-not ('CoopPaint.Ini' -as [type])) {
    Add-Type -Namespace CoopPaint -Name Ini -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern bool WritePrivateProfileString(string section, string key, string value, string file);'
}
$null = [CoopPaint.Ini]::WritePrivateProfileString('SinglePlayer', 'PlayerPaint', $(if ($env:COOP_PAINT_GUEST) { 'stock' } else { 'tiger_urban' }), ($paintIni -f 0))
$null = [CoopPaint.Ini]::WritePrivateProfileString('SinglePlayer', 'PlayerPaint', $(if ($env:COOP_PAINT_GUEST) { 'tiger_urban' } else { 'stock' }), ($paintIni -f 1))
