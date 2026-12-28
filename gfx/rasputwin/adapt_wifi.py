"""One change to RasPutWin's Wi-Fi driver: take the adapter's address from the registry first.

Their firmware publishes the board's address; other firmware does not, and the driver then
uses a fixed made-up one. Install-Wifi.ps1 stores the address Windows already uses.
"""
import sys
from pathlib import Path

path = Path(sys.argv[1]) / 'drivers/brcmfmac_sdio/brcmfmac_sdio.c'
text = path.read_bytes().decode('utf-8')
nl = '\r\n' if '\r\n' in text else '\n'
anchor = '    /* 1. Primary zero-race source: UEFI Runtime Variable'
assert text.count(anchor) == 1, 'anchor not found exactly once'
block = '''    /* 0. The address Windows was already using, saved by the installer */
    {
        WDFKEY key = NULL;
        UNICODE_STRING savedName;
        UCHAR saved[6] = { 0 };
        ULONG savedLen = 0;
        ULONG savedType = 0;

        RtlInitUnicodeString(&savedName, L"WifiMac");
        if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ,
                                                          WDF_NO_OBJECT_ATTRIBUTES, &key))) {
            NTSTATUS query = WdfRegistryQueryValue(key, &savedName, sizeof(saved), saved,
                                                   &savedLen, &savedType);
            WdfRegistryClose(key);
            if (NT_SUCCESS(query) && savedType == REG_BINARY && savedLen == sizeof(saved) &&
                (saved[0] & 0x01U) == 0U) {
                RtlCopyMemory(WifiMac, saved, sizeof(saved));
                return;
            }
        }
    }

'''.replace('\n', nl)
path.write_bytes(text.replace(anchor, block + anchor).encode('utf-8'))
