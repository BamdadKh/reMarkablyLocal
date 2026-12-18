# Draws one page of a PDF to a PNG with the renderer built into Windows (Windows.Data.Pdf), and prints the
# page's width and height in 1/96 inch. Used by pdfrender.ts.
param([string]$Pdf, [int]$Page, [string]$Out, [int]$Width)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$null = [Windows.Data.Pdf.PdfDocument, Windows.Data.Pdf, ContentType = WindowsRuntime]
$null = [Windows.Storage.StorageFile, Windows.Storage, ContentType = WindowsRuntime]

# PowerShell cannot await Windows' own tasks directly.
$asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
  $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 }
function Wait-Result($operation, $type) {
  $method = $asTask | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' }
  $method.MakeGenericMethod($type).Invoke($null, @($operation)).GetAwaiter().GetResult()
}
function Wait-Action($action) {
  $method = $asTask | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' }
  $null = $method.Invoke($null, @($action)).GetAwaiter().GetResult()
}

$file = Wait-Result ([Windows.Storage.StorageFile]::GetFileFromPathAsync($Pdf)) ([Windows.Storage.StorageFile])
$document = Wait-Result ([Windows.Data.Pdf.PdfDocument]::LoadFromFileAsync($file)) ([Windows.Data.Pdf.PdfDocument])
$sheet = $document.GetPage($Page)
function Save-Page([int]$asked) {
  $options = New-Object Windows.Data.Pdf.PdfPageRenderOptions
  $options.DestinationWidth = $asked
  $stream = New-Object Windows.Storage.Streams.InMemoryRandomAccessStream
  Wait-Action ($sheet.RenderToStreamAsync($stream, $options))
  $reader = [System.IO.WindowsRuntimeStreamExtensions]::AsStreamForRead($stream.GetInputStreamAt(0))
  $target = [System.IO.File]::Create($Out)
  try { $reader.CopyTo($target) } finally { $target.Close() }
}
Save-Page $Width
# Windows enlarges the picture by the screen's zoom setting: draw again, asking for that much less.
$head = [System.IO.File]::ReadAllBytes($Out)[16..19]
[array]::Reverse($head)
$made = [System.BitConverter]::ToInt32($head, 0)
if ($made -gt $Width * 1.05) { Save-Page ([int]($Width * $Width / $made)) }
[string]::Format([cultureinfo]::InvariantCulture, '{0} {1}', $sheet.Size.Width, $sheet.Size.Height)
