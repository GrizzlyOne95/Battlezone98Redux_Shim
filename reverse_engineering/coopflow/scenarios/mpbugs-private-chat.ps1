# Stock bug pack (mpbugs map, Run-BZRMpBugs.ps1 -Case PrivateChat): a long ally
# or whisper chat line ends the receiving player's game (#1835). Net::Receive
# builds "<From: name> text" in a 100-byte stack buffer with no limit.
#
# The guest opens the chat line, picks the next recipient after "all" with the
# Down key and types. A short line first, as the control: the host must log it
# as "Chat Message: <From: ...". Then a long one. Stock: the host exits. Fixed:
# the host keeps running, logs the line cut to 99 characters, and still
# receives a third, short line.
#
# The fix has no switch, so -Expect Stock needs a build without it (the
# installed one: no -OpenShimRepo). All input is posted; no focus is taken.
param([ValidateSet('Stock','Fixed')][string]$Expect = 'Stock',
      [int]$Receiver = 0,
      [int]$Sender = 1,
      # The stock chat box takes 239 characters.
      [ValidateRange(100,239)][int]$LongLength = 200,
      [int]$SettleSeconds = 6)

$script:CRFlowSkipParity = $true   # chat is per-client UI
$VK = @{ Enter = 0x0D; Down = 0x28; Esc = 0x1B }
$senderPid = (Get-CRFlowClient $Sender).pid
$receiverPid = (Get-CRFlowClient $Receiver).pid
$gameLog = Join-Path (Get-CRFlowClient $Receiver).dir 'logs\BZLogger.txt'
$shimLog = Join-Path (Get-CRFlowClient $Receiver).dir 'logs\openshim.log'
$gameMark = (Get-Item -LiteralPath $gameLog).Length

function Entry { Invoke-CRFlow $Sender 'return exu.GetTextEntryDebugState()' }
function Get-ReceivedLines {
    $text = (Read-CRFlowShared $gameLog $gameMark).Text
    @([regex]::Matches($text, '(?m)Chat Message: (<From: [^\r\n]*)') | ForEach-Object { $_.Groups[1].Value })
}
# The game remembers the recipient, and each Down moves one step further round
# the list (allies, the player, all), so a third Down would go back to "all".
function Send-PrivateChat([string]$Text, [switch]$SameRecipient) {
    Send-CRFlowKey $Sender $VK.Enter
    Start-Sleep -Milliseconds 700
    $s = Entry
    if (-not $s.chatOpen) { throw "chat line did not open: $($s | ConvertTo-Json -Compress)" }
    if (-not $SameRecipient) {
        Send-CRFlowKey $Sender $VK.Down   # next recipient
        Start-Sleep -Milliseconds 300
    }
    Send-BZRClientText $senderPid $Text
    Start-Sleep -Milliseconds 700
    Send-CRFlowKey $Sender $VK.Enter
}
function Wait-Received([string]$Marker, [int]$TimeoutSeconds = 10) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do {
        $hit = @(Get-ReceivedLines | Where-Object { $_.Contains($Marker) })
        if ($hit.Count) { return $hit[0] }
        if (-not (Get-Process -Id $receiverPid -ErrorAction SilentlyContinue)) { return $null }
        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $deadline)
    $null
}

Invoke-CRFlowStep 'control: a short private line arrives' {
    Start-Sleep -Seconds $SettleSeconds
    Send-PrivateChat 'short one'
    $line = Wait-Received 'short one'
    if (-not $line) { throw 'the receiver did not log the short private line' }
    @{ line = $line }
}

if ($Expect -eq 'Stock') { $script:CRFlowExpectedExit += $receiverPid }
$long = Invoke-CRFlowStep "a private line with $LongLength characters" {
    Send-PrivateChat ('long ' + ('x' * ($LongLength - 5)))
    $line = Wait-Received '> long '
    # A stopped game can take a moment to go while it writes its crash report.
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt 10 -and (Get-Process -Id $receiverPid -ErrorAction SilentlyContinue)) {
        Start-Sleep -Milliseconds 250
    }
    @{ line = $line; length = "$line".Length
       alive = [bool](Get-Process -Id $receiverPid -ErrorAction SilentlyContinue) }
}

if ($Expect -eq 'Stock') {
    # The uncut line is logged just before the exit; without it the game may
    # have ended for another reason.
    Add-CRFlowCheck 'stock: the long private line ends the receiving game' ([bool](-not $long.alive -and $long.length -gt 99)) $long
} else {
    Add-CRFlowCheck 'fixed: the receiving game keeps running' ([bool]$long.alive) $long
    Add-CRFlowCheck 'fixed: the line is cut to 99 characters' ($long.length -eq 99) $long
    $after = Invoke-CRFlowStep 'a short private line still arrives afterwards' {
        Send-PrivateChat 'after it' -SameRecipient
        @{ line = (Wait-Received 'after it') }
    }
    Add-CRFlowCheck 'fixed: later private lines arrive whole' ("$($after.line)".EndsWith('> after it')) $after
    $lines = @([regex]::Matches((Read-CRFlowShared $shimLog 0).Text, '(?m)^.*CHATBOUNDS.*$') | ForEach-Object { $_.Value.Trim() })
    Add-CRFlowCheck 'fixed: the bounds are installed and logged the cut' ([bool](@($lines -match 'bounds installed').Count -and @($lines -match 'cut a private').Count)) @{ lines = $lines }
}
