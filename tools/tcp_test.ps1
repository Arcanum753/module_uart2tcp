# tcp_test.ps1 — быстрый тест TCP-сессии module_uart2tcp.
#
# Подключается к TCP-серверу моста (по умолчанию 192.168.88.116:3333),
# при необходимости отправляет строку и печатает принятый поток.
#
# Примеры:
#   .\tcp_test.ps1 -Text "HELLO"
#       отправить HELLO БЕЗ CR/LF — на дисплее цели строка останется видимой
#   .\tcp_test.ps1 -Text "HELLO" -CrLf
#       отправить HELLO с CRLF — прошивка цели очистит строку эха
#   .\tcp_test.ps1 -ReadSec 5
#       только читать поток (uptime) 5 секунд
#   .\tcp_test.ps1 -Text "HELLO" -HostName 192.168.88.116 -Port 3333
#
# Код возврата: 0 — подключились и отработали, 1 — ошибка подключения.

param(
    [string]$HostName = "192.168.88.116",
    [int]$Port = 3333,
    [string]$Text = "",
    [switch]$CrLf,
    [int]$ReadSec = 2
)

$ErrorActionPreference = "Stop"

$client = [System.Net.Sockets.TcpClient]::new()
try {
    $client.Connect($HostName, $Port)
} catch {
    Write-Host "CONNECT FAILED: $($_.Exception.Message)"
    exit 1
}
$stream = $client.GetStream()
Write-Host "connected ${HostName}:$Port"

function Read-Until([int]$seconds) {
    $buf = New-Object byte[] 4096
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $text = ""
    while ($sw.Elapsed.TotalSeconds -lt $seconds) {
        if ($stream.DataAvailable) {
            $n = $stream.Read($buf, 0, $buf.Length)
            if ($n -le 0) { break }
            $text += [Text.Encoding]::ASCII.GetString($buf, 0, $n)
        }
        Start-Sleep -Milliseconds 40
    }
    return $text
}

if ($Text.Length -gt 0) {
    $payload = $Text
    if ($CrLf) { $payload += "`r`n" }
    $bytes = [Text.Encoding]::ASCII.GetBytes($payload)
    $stream.Write($bytes, 0, $bytes.Length)
    $stream.Flush()
    Write-Host ("sent {0} bytes: {1}" -f $bytes.Length, ($payload -replace "`r", "<CR>" -replace "`n", "<LF>"))
}

$rx = Read-Until $ReadSec
if ($rx.Length -gt 0) {
    Write-Host "--- received ---"
    Write-Host (($rx -replace "`r", "<CR>") -replace "`n", "<LF>`n")
} else {
    Write-Host "--- received: nothing ---"
}

$client.Close()
exit 0
