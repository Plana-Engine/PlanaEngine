foreach ($Seconds in 0, 1) {
    $Ended = Start-Process cmd.exe "/c exit" -NoNewWindow -PassThru
    Start-Sleep -Seconds $Seconds
    Write-Output "ended $Seconds s ago:"
    try { $Ended.WaitForExit(); Write-Output "  WaitForExit: fine, HasExited $($Ended.HasExited)" } catch { Write-Output "  WaitForExit: $_" }
    $Ended = Start-Process cmd.exe "/c exit" -NoNewWindow -PassThru
    Start-Sleep -Seconds $Seconds
    try { $null = $Ended.get_Handle(); Write-Output "  Handle: fine" } catch { Write-Output "  Handle: $_" }
}
