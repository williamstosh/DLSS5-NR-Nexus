# A source-built host receipt identifies applied adaptations only. The absence of
# an adaptation is represented by omission, not a JSON null marker.
function ConvertTo-ReShadeSourceReceiptJson {
    param(
        [Parameter(Mandatory)][Collections.IDictionary]$Receipt,
        $Compatibility,
        $BridgeHdr
    )
    if ($null -ne $Compatibility) { $Receipt['compatibility'] = $Compatibility }
    if ($null -ne $BridgeHdr) { $Receipt['bridgeHdr'] = $BridgeHdr }
    $Receipt | ConvertTo-Json -Depth 8
}
