# Dark Arisen x86 binary evidence

Offline analysis of `M:\SteamLibrary\steamapps\common\DDDA\DDDA.exe`. SHA-256 `19facc2642f79a09d14ce55eace5f228161f2f8bab60ec67eb3c6196cc6277b8`.
Run `python tools/dd1_re/analyze_ddda.py` from the repository root with Python 3.7+. The analyzer reads only the executable and regenerates this report, `ddda_analysis.json` and `games/dd1_coop/src/signatures.generated.hpp`. A hash mismatch or ambiguous signature stops generation.

All address pairs are hexadecimal **VA/RVA** at preferred base `00400000`. Sizes and file offsets below are hexadecimal. No live observations were made.

| Section | Start | Virtual size | Raw offset | Raw size |
|---|---|---:|---:|---:|
| .text | `00401000/00001000` | F9BDFB | 400 | F9BE00 |
| .rdata | `0139D000/00F9D000` | 283991 | F9C200 | 283A00 |
| .data | `01621000/01221000` | 38A1E0 | 121FC00 | 255600 |
| .rsrc | `019AC000/015AC000` | 3E6F8 | 1475200 | 3E800 |
| .bind | `019EB000/015EB000` | 20D70 | 14B3A00 | 20D70 |

## Type registration · VERIFIED STATIC

The x86 stubs push flags, allocation size, parent and literal name, load ECX with a writable global and call `00CF5780/008F5780`. The shared routine stores the name at +4, links the parent at +0x10 and packs size and flags at +0x18. Each stub installs a descriptor vptr at the same ECX address with `C7 05`.

| Type | Name | Registration | Size (hex) | MtDTI | Descriptor vtable | Factory (+4) |
|---|---|---|---:|---|---|---|
| sPlayerManager | `0155F010/0115F010` | `0132C5A0/00F2C5A0` | 9B8 | `0198B438/0158B438` | `0155F90C/0115F90C` | `0047DEF0/0007DEF0` |
| sPawnManager | `0155EEB0/0115EEB0` | `0132C540/00F2C540` | 1588 | `0198B408/0158B408` | `0155EFBC/0115EFBC` | `00479E30/00079E30` |
| sEnemyManager | `0155BBCC/0115BBCC` | `0132B8F0/00F2B8F0` | 87C | `0198AF40/0158AF40` | `0155BCAC/0115BCAC` | `00433B90/00033B90` |
| sUnit | `0142A384/0102A384` | `0137F3D0/00F7F3D0` | 19F370 | `018D09E4/014D09E4` | `01429F08/01029F08` | `00DB72E0/009B72E0` |
| sUnitManager | `01565538/01165538` | `0132D700/00F2D700` | 60 | `0198BFE4/0158BFE4` | `015D6E34/011D6E34` | `00A268E0/006268E0` |
| sSound | `0142B590/0102B590` | `0137F6F0/00F7F6F0` | 51560 | `018D0C00/014D0C00` | `0142AC90/0102AC90` | `00DDB200/009DB200` |
| sSave | `01560814/01160814` | `0132C960/00F2C960` | 21B0F0 | `0198B698/0158B698` | `015617CC/011617CC` | `0048CF00/0008CF00` |
| uPlayer | `015E9050/011E9050` | `0136FFA0/00F6FFA0` | 5A10 | `019A3708/015A3708` | `015E9414/011E9414` | `00B558C0/007558C0` |
| uCmc | `015E83D8/011E83D8` | `0136FEE0/00F6FEE0` | 58E0 | `019A36B0/015A36B0` | `015E87AC/011E87AC` | `00B531E0/007531E0` |
| cAIActionInterfaceCmc | `01570760/01170760` | `01334460/00F34460` | 280 | `0198DD80/0158DD80` | `01570FB8/01170FB8` | `00540A60/00140A60` |
| cPwnMsgArcManager | `0158BFE0/0118BFE0` | `013400E0/00F400E0` | 44 | `01993290/01593290` | `0159610C/0119610C` | `0078B6C0/0038B6C0` |
| cPwnMsgLoadManager | `0158BFCC/0118BFCC` | `01340020/00F40020` | 144 | `01993240/01593240` | `015960D4/011960D4` | `00789CC0/00389CC0` |
| cPlActCmcTalk | `015E022C/011E022C` | `0136D4C0/00F6D4C0` | 78 | `019A15A0/015A15A0` | `015E2830/011E2830` | `00AC4B20/006C4B20` |
| rCmcMsgConfig | `01615CA8/01215CA8` | `0137B170/00F7B170` | 78 | `019A810C/015A810C` | `01615CF8/01215CF8` | `00CB4330/008B4330` |
| cPawnInfo | `01594E00/01194E00` | `0133FC60/00F3FC60` | 88 | `01993050/01593050` | `01594E3C/01194E3C` | `0077C250/0037C250` |
| cOnlinePawnInfo | `0158CDBC/0118CDBC` | `0133FB80/00F3FB80` | 100 | `01992FE8/01592FE8` | `01594D6C/01194D6C` | `0077ACA0/0037ACA0` |
| cNetStoragePawn | `0158CA7C/0118CA7C` | `0137A1D0/00F7A1D0` | A0 | `019A79AC/015A79AC` | `01612BEC/01212BEC` | `00C9E360/0089E360` |
| cNetPawnList | `0158CAC0/0118CAC0` | `01379D70/00F79D70` | 5600 | `019A77A4/015A77A4` | `01612944/01212944` | `00C97440/00897440` |
| sUnitExt | `0156549C/0116549C` | `0132D6A0/00F2D6A0` | 19F390 | `0198BFBC/0158BFBC` | `01565530/01165530` | `004B9480/000B9480` |
| sSoundExt | `01562F88/01162F88` | `0132D4C0/00F2D4C0` | 517E0 | `0198BEF4/0158BEF4` | `01564C30/01164C30` | `004AC870/000AC870` |
| sStorage | `01564F04/01164F04` | `0132D580/00F2D580` | 62C | `0198BF44/0158BF44` | `01564F60/01164F60` | `004B7170/000B7170` |
| sStorageExt | `01564F68/01164F68` | `0132D5E0/00F2D5E0` | A70 | `0198BF6C/0158BF6C` | `01564FB8/01164FB8` | `004B7580/000B7580` |

## Instance identity · VERIFIED STATIC

For allocating factories the descriptor push and +0x1C load precede a virtual allocator call. Follow the success arm to a direct call/jump or inline initializer. The primary vptr store is selected by a second check. Entry +0x10 of the instance table points to `mov eax, descriptor / ret`, excluding embedded objects and temporary base vtables. Inline addresses mark blocks inside the factory. These labels do not establish callable ABIs.

| Class | Path | Transfer | Initializer | vptr store | Instance vtable | Type getter |
|---|---|---|---|---|---|---|
| sPlayerManager | direct | `0047DF18/0007DF18` | `0047DF20/0007DF20` | `0047DF42/0007DF42` | `0155F8B8/0115F8B8` | `0047DEE0/0007DEE0` |
| sPawnManager | direct | `00479E5B/00079E5B` | `00479E70/00079E70` | `00479E79/00079E79` | `0155EF94/0115EF94` | `00479D90/00079D90` |
| sEnemyManager | direct | `00433BB8/00033BB8` | `00433BC0/00033BC0` | `00433BE4/00033BE4` | `0155BC60/0115BC60` | `00433B80/00033B80` |
| sUnit | direct | `00DB730E/009B730E` | `00DB6060/009B6060` | `00DB6072/009B6072` | `0142A2C8/0102A2C8` | `00DB62C0/009B62C0` |
| sUnitManager | base via sScrOmManager (factory returns null) | `0049D003/0009D003` | `004BA020/000BA020` | `004BA028/000BA028` | `01565548/01165548` | `004BA010/000BA010` |
| sSound | direct | `00DDB22A/009DB22A` | `00DD5ED0/009D5ED0` | `00DD5EDE/009D5EDE` | `0142B1B8/0102B1B8` | `00DD6510/009D6510` |
| sSave | direct | `0048CF2B/0008CF2B` | `004980F0/000980F0` | `004980FD/000980FD` | `01561750/01161750` | `0048BBF0/0008BBF0` |
| uPlayer | direct | `00B558EB/007558EB` | `00B55900/00755900` | `00B5590D/0075590D` | `015E90D0/011E90D0` | `00B55870/00755870` |
| uCmc | direct | `00B5320B/0075320B` | `00B53220/00753220` | `00B53226/00753226` | `015E8468/011E8468` | `00B531D0/007531D0` |
| cAIActionInterfaceCmc | direct | `00540A8B/00140A8B` | `00540B60/00140B60` | `00540B7C/00140B7C` | `01570F40/01170F40` | `005375E0/001375E0` |
| cPwnMsgArcManager | inline | — | `0078B6E5/0038B6E5` | `0078B6E8/0038B6E8` | `015960F8/011960F8` | `0078B6B0/0038B6B0` |
| cPwnMsgLoadManager | direct | `00789CE8/00389CE8` | `00789CF0/00389CF0` | `00789CF0/00389CF0` | `0159608C/0119608C` | `00788B30/00388B30` |
| cPlActCmcTalk | direct | `00AC4B45/006C4B45` | `00AC1E20/006C1E20` | `00AC1E8F/006C1E8F` | `015E27F8/011E27F8` | `00AC1E10/006C1E10` |
| rCmcMsgConfig | inline | — | `00CB4358/008B4358` | `00CB435F/008B435F` | `01615CB8/01215CB8` | `00CB4310/008B4310` |
| cPawnInfo | inline | — | `0077C27B/0037C27B` | `0077C27E/0037C27E` | `01594E28/01194E28` | `0077C110/0037C110` |
| cOnlinePawnInfo | direct | `0077ACCA/0037ACCA` | `0077ACE0/0037ACE0` | `0077ACE8/0037ACE8` | `0155DAD8/0115DAD8` | `00436DD0/00036DD0` |
| cNetStoragePawn | inline | — | `00C9E38E/0089E38E` | `00C9E391/0089E391` | `01612BD8/01212BD8` | `00C9E2F0/0089E2F0` |
| cNetPawnList | direct | `00C97469/00897469` | `00C97480/00897480` | `00C97488/00897488` | `01612930/01212930` | `00C97430/00897430` |
| sUnitExt | direct | `004B94AB/000B94AB` | `004B94C0/000B94C0` | `004B94CD/000B94CD` | `015654E0/011654E0` | `004B9460/000B9460` |
| sSoundExt | direct | `004AC898/000AC898` | `004AC8A0/000AC8A0` | `004AC8AF/000AC8AF` | `01564BF8/01164BF8` | `004AC120/000AC120` |
| sStorage | direct | `004B719B/000B719B` | `004B71B0/000B71B0` | `004B71B9/000B71B9` | `01564F3C/01164F3C` | `004B7160/000B7160` |
| sStorageExt | direct | `004B75A8/000B75A8` | `004B75B0/000B75B0` | `004B75C5/000B75C5` | `01564F94/01164F94` | `004B74A0/000B74A0` |

## Manager slots · VERIFIED STATIC

Each absolute store uses the register that installed the matching primary vptr. Counts include byte references of the form `8B /r [disp32]` in .text. Dereferenced objects, lifetime and party membership **NEEDS LIVE SPIKE**.

| Class | Global pointer slot | Store | Source | MOV loads | Example load |
|---|---|---|---|---:|---|
| sPlayerManager | `018FA4EC/014FA4EC` | `0047E0DE/0007E0DE` | ESI | 668 | `00407E98/00007E98` |
| sPawnManager | `018FA4E8/014FA4E8` | `00479F21/00079F21` | EDI | 21 | `0047359C/0007359C` |
| sEnemyManager | `018FA4B0/014FA4B0` | `00433BEA/00033BEA` | ESI | 115 | `00487B83/00087B83` |
| sUnit | `018D09E0/014D09E0` | `00DB6228/009B6228` | ESI | 703 | `00401A07/00001A07` |
| sSound | `018D0BD8/014D0BD8` | `00DD6261/009D6261` | EDI | 1267 | `004016F4/000016F4` |
| sSave | `018FA4F8/014FA4F8` | `00498169/00098169` | EDI | 197 | `0040FA0B/0000FA0B` |
| sStorage | `018FA518/014FA518` | `004B71F6/000B71F6` | ESI | 36 | `004022F1/000022F1` |

`sUnitManager` returns zero (`33 C0 C3`) in its factory slot. The indicated transfer is from the initializer of its registered child `sScrOmManager`. No dedicated base singleton was established. Keep it unresolved.

`sUnitExt` calls the base constructor at call site `004B94C6/000B94C6` before installing its derived vptr. The probe accepts either table for this slot.

`sSoundExt` calls the base constructor at call site `004AC8A6/000AC8A6` before installing its derived vptr. The probe accepts either table for this slot.

`sStorageExt` calls the base constructor at call site `004B75B5/000B75B5` before installing its derived vptr. The probe accepts either table for this slot.

## Imports · VERIFIED STATIC

Standard and delay tables were walked. Sites are absolute `FF 15` calls or `FF 25` jumps via each IAT slot. Register-mediated uses can escape this list. File imports alone do not identify a save or an upload. No Steam P2P interface getter was found among these imports.

| DLL | Symbol | Delay | IAT | Indirect sites |
|---|---|---|---|---|
| steam_api.dll | SteamAPI_Init | False | `0139D454/00F9D454` | `00407A20/00007A20` |
| steam_api.dll | SteamAPI_RegisterCallback | False | `0139D458/00F9D458` | `00408466/00008466`, `00757B1D/00357B1D`, `0075DB2D/0035DB2D` |
| steam_api.dll | SteamAPI_UnregisterCallback | False | `0139D45C/00F9D45C` | `0040844D/0000844D`, `00408533/00008533`, `004085EB/000085EB`, `00757A69/00357A69`, `00757B04/00357B04`, `0075D3AD/0035D3AD`, `0075DB14/0035DB14` |
| steam_api.dll | SteamUser | False | `0139D460/00F9D460` | `0040FA05/0000FA05`, `00467775/00067775`, `004B7AAC/000B7AAC`, `00CA4273/008A4273`, `00CA42C3/008A42C3`, `00D2A363/0092A363`, `00D2A3D8/0092A3D8`, `00D2A545/0092A545` |
| steam_api.dll | SteamAPI_RunCallbacks | False | `0139D464/00F9D464` | `0041DDF0/0001DDF0` |
| steam_api.dll | SteamRemoteStorage | False | `0139D468/00F9D468` | `004B7D49/000B7D49`, `00DA2C23/009A2C23`, `00DA3196/009A3196`, `00DA328F/009A328F`, `00DA3BAE/009A3BAE` |
| steam_api.dll | SteamFriends | False | `0139D46C/00F9D46C` | `0069D509/0029D509`, `006C2132/002C2132`, `00B9E623/0079E623`, `00C9684A/0089684A`, `00D25DDE/00925DDE`, `00D25E04/00925E04`, `00D25F05/00925F05`, `00D2A44B/0092A44B`, `00D2A484/0092A484` |
| steam_api.dll | SteamAPI_UnregisterCallResult | False | `0139D470/00F9D470` | `00CA23D5/008A23D5`, `00CA434F/008A434F`, `00D26172/00926172`, `00D261F2/009261F2`, `00DA2DE2/009A2DE2` |
| steam_api.dll | SteamAPI_RegisterCallResult | False | `0139D474/00F9D474` | `00CA437D/008A437D`, `00D261A7/009261A7`, `00DA2E10/009A2E10` |
| steam_api.dll | SteamUserStats | False | `0139D478/00F9D478` | `00D2745A/0092745A`, `00D27EF8/00927EF8`, `00D27FE4/00927FE4`, `00D282AD/009282AD`, `00D28322/00928322`, `00D28652/00928652`, `00D286EF/009286EF`, `00D96F9A/00996F9A`, `00D97002/00997002`, `00DA325B/009A325B`, `00DA3566/009A3566`, `00DA3606/009A3606`, `00DA383E/009A383E`, `00DA38CC/009A38CC`, `00DA3E24/009A3E24` |
| steam_api.dll | SteamScreenshots | False | `0139D47C/00F9D47C` | `00DA9644/009A9644` |
| steam_api.dll | SteamApps | False | `0139D480/00F9D480` | — |
| steam_api.dll | SteamAPI_Shutdown | False | `0139D484/00F9D484` | `00407AB9/00007AB9`, `00407AE8/00007AE8` |
| steam_api.dll | SteamUtils | False | `0139D488/00F9D488` | `00407A4D/00007A4D`, `0041E231/0001E231`, `0075D477/0035D477`, `0075D857/0035D857`, `00D97410/00997410`, `00DF3113/009F3113` |
| KERNEL32.dll | CreateFileW | False | `0139D07C/00F9D07C` | `01309AB6/00F09AB6` |
| KERNEL32.dll | CreateFileA | False | `0139D220/00F9D220` | `01308166/00F08166` |
| KERNEL32.dll | WriteFile | False | `0139D234/00F9D234` | `00D0D941/0090D941`, `00D0DC1A/0090DC1A`, `012F9D2C/00EF9D2C`, `01303F4B/00F03F4B`, `01303FA4/00F03FA4`, `01304112/00F04112`, `013041EC/00F041EC`, `013042ED/00F042ED`, `01304344/00F04344` |
| DINPUT8.dll | DirectInput8Create | False | `0139D038/00F9D038` | `012E1B8A/00EE1B8A` |

### Input and storage call sites

**VERIFIED STATIC** DirectInput8Create has an IAT jump thunk at `012E1B8A/00EE1B8A`. Three direct calls target it at `00DF44EC/009F44EC`, `00DFA187/009FA187`, `00E051ED/00A051ED`.

The direct CreateFileW call pushes `CONOUT$` at `01461000/01061000`. The `DDDA.sav` literal at `01564F1C/01164F1C` has five push sites at `004B72C9/000B72C9`, `004B72E6/000B72E6`, `004B7310/000B7310`, `004B8493/000B8493`, `004B878D/000B878D`.

At `004B72BA/000B72BA` code loads the SteamRemoteStorage import into EDI. The first three filename pushes feed virtual calls through +0x28, +0x30 and +4. A second path loads the same import into EBP at `004B7392/000B7392`, selects a string from object +0x4C8, pushes EDI, EBX and that string, then calls slot zero at `004B73BE/000B73BE`.

**NEEDS LIVE SPIKE** Correlate that slot-zero candidate with actual serialized bytes, filename and completion before treating it as a write. Trace the caller back to sSave. The generic WriteFile sites and cloud dispatch do not establish the serialization boundary or a Rift upload.

## Masked signatures · VERIFIED STATIC

All 29 signatures matched exactly once over the full .text virtual extent, including overlapping starts. `??` masks each address or rel32 byte. Repeated registration shapes use nearby decoded registration context with intervening unknown bytes masked. Add the decimal offset to the hit and read a little-endian VA. Require both site and operand to agree with this build. A unique registration signature identifies metadata, not a safe detour.

### sPlayerManager MtDTI

Site `0132C5A0/00F2C5A0` · operand +22 · target `0198B438/0158B438` · count **1**

```text
6A 00 6A 00 6A 00 68 B8 09 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 68 F0 01 00 00
```

### sPlayerManager slot

Site `0047E0DE/0007E0DE` · operand +2 · target `018FA4EC/014FA4EC` · count **1**

```text
89 35 ?? ?? ?? ?? 89 BE 70 09 00 00 89 BE 74 09 00 00 89 BE 78 09 00 00
```

### sPawnManager MtDTI

Site `0132C540/00F2C540` · operand +22 · target `0198B408/0158B408` · count **1**

```text
6A 00 6A 00 6A 00 68 88 15 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sPawnManager slot

Site `00479F11/00079F11` · operand +18 · target `018FA4E8/014FA4E8` · count **1**

```text
89 9F 60 15 00 00 C7 87 50 15 00 00 ?? ?? ?? ?? 89 3D ?? ?? ?? ?? E8 ?? ?? ?? ?? 5E 8B C7 5B C3
```

### sEnemyManager MtDTI

Site `0132B8F0/00F2B8F0` · operand +22 · target `0198AF40/0158AF40` · count **1**

```text
6A 00 6A 00 6A 00 68 7C 08 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sEnemyManager slot

Site `00433BEA/00033BEA` · operand +2 · target `018FA4B0/014FA4B0` · count **1**

```text
89 35 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B C6 89 7E 60 E8 ?? ?? ?? ?? 89 BE 6C 08 00 00 89 BE 70 08 00 00
```

### sUnit MtDTI

Site `0137F3D0/00F7F3D0` · operand +22 · target `018D09E4/014D09E4` · count **1**

```text
6A 00 6A 00 6A 00 68 70 F3 19 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sUnit slot

Site `00DB6228/009B6228` · operand +2 · target `018D09E0/014D09E0` · count **1**

```text
89 35 ?? ?? ?? ?? 89 86 20 06 00 00 83 C8 FF 89 86 30 0D 00 00 89 86 34 0D 00 00
```

### sUnitManager MtDTI

Site `0132D700/00F2D700` · operand +19 · target `0198BFE4/0158BFE4` · count **1**

```text
6A 00 6A 01 6A 00 6A 60 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 68 50 08 00 00
```

### sSound MtDTI

Site `0137F6F0/00F7F6F0` · operand +22 · target `018D0C00/014D0C00` · count **1**

```text
6A 00 6A 00 6A 00 68 60 15 05 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sSound slot

Site `00DD6261/009D6261` · operand +2 · target `018D0BD8/014D0BD8` · count **1**

```text
89 3D ?? ?? ?? ?? 0F 57 C9 C6 47 1C 01 C7 87 48 CD 04 00 80 00 00 00
```

### sSave MtDTI

Site `0132C960/00F2C960` · operand +22 · target `0198B698/0158B698` · count **1**

```text
6A 00 6A 00 6A 00 68 F0 B0 21 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sSave slot

Site `00498169/00098169` · operand +2 · target `018FA4F8/014FA4F8` · count **1**

```text
89 3D ?? ?? ?? ?? 89 5F 24 89 5F 28 88 5F 30 E8 ?? ?? ?? ?? 8B 10 83 C4 04 6A 10 8B C8
```

### uPlayer MtDTI

Site `0136FFA0/00F6FFA0` · operand +22 · target `019A3708/015A3708` · count **1**

```text
6A 00 6A 00 6A 00 68 10 5A 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### uCmc MtDTI

Site `0136FEE0/00F6FEE0` · operand +22 · target `019A36B0/015A36B0` · count **1**

```text
6A 00 6A 00 6A 00 68 E0 58 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### cAIActionInterfaceCmc MtDTI

Site `01334460/00F34460` · operand +22 · target `0198DD80/0158DD80` · count **1**

```text
6A 00 6A 00 6A 00 68 80 02 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 30
```

### cPwnMsgArcManager MtDTI

Site `013400E0/00F400E0` · operand +19 · target `01993290/01593290` · count **1**

```text
6A 00 6A 00 6A 00 6A 44 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 68 38 01 00 00
```

### cPwnMsgLoadManager MtDTI

Site `01340020/00F40020` · operand +22 · target `01993240/01593240` · count **1**

```text
6A 00 6A 00 6A 00 68 44 01 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### cPlActCmcTalk MtDTI

Site `0136D440/00F6D440` · operand +147 · target `019A15A0/015A15A0` · count **1**

```text
6A 00 6A 00 6A 00 6A 74 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 74 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 78 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 74 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 74 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 78
```

### rCmcMsgConfig MtDTI

Site `0137B110/00F7B110` · operand +115 · target `019A810C/015A810C` · count **1**

```text
6A 00 6A 00 6A 00 6A 10 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 78 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 14
```

### cPawnInfo MtDTI

Site `0133FC20/00F3FC20` · operand +86 · target `01993050/01593050` · count **1**

```text
6A 00 6A 00 6A 00 6A 50 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 68 88 00 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### cOnlinePawnInfo MtDTI

Site `0133FB40/00F3FB40` · operand +86 · target `01992FE8/01592FE8` · count **1**

```text
6A 00 6A 00 6A 00 68 A8 00 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 68 00 01 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### cNetStoragePawn MtDTI

Site `0137A1D0/00F7A1D0` · operand +22 · target `019A79AC/015A79AC` · count **1**

```text
6A 00 6A 00 6A 00 68 A0 00 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 68 78 15 00 00
```

### cNetPawnList MtDTI

Site `01379D70/00F79D70` · operand +22 · target `019A77A4/015A77A4` · count **1**

```text
6A 00 6A 00 6A 00 68 00 56 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sUnitExt MtDTI

Site `0132D6A0/00F2D6A0` · operand +22 · target `0198BFBC/0158BFBC` · count **1**

```text
6A 00 6A 00 6A 00 68 90 F3 19 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sSoundExt MtDTI

Site `0132D4C0/00F2D4C0` · operand +22 · target `0198BEF4/0158BEF4` · count **1**

```text
6A 00 6A 00 6A 00 68 E0 17 05 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sStorage MtDTI

Site `0132D580/00F2D580` · operand +22 · target `0198BF44/0158BF44` · count **1**

```text
6A 00 6A 00 6A 00 68 2C 06 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3
```

### sStorage slot

Site `004B71F6/000B71F6` · operand +2 · target `018FA518/014FA518` · count **1**

```text
89 35 ?? ?? ?? ?? C7 86 98 04 00 00 FF FF FF FF E8 ?? ?? ?? ?? 83 C4 08 8B C6 C3
```

### sStorageExt MtDTI

Site `0132D5E0/00F2D5E0` · operand +22 · target `0198BF6C/0158BF6C` · count **1**

```text
6A 00 6A 00 6A 00 68 70 0A 00 00 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 68 ?? ?? ?? ?? C7 05 ?? ?? ?? ?? ?? ?? ?? ?? E8 ?? ?? ?? ?? 59 C3 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 6A 00 6A 00 6A 00 6A 20
```

## Phase 1B · NEEDS LIVE SPIKE

Phase 1A only samples descriptors and manager vptrs. A stable sample does not prove
a game-thread safe point. Establish a frame boundary and distinguish load, cutscene,
save and teardown before attempting mutations. Use disposable offline profiles and
a reversible test harness for future gameplay experiments. Stop on any unknown build,
ambiguous site, stale object or unexpected persistence.

### A. Extra puppet X

Trace sPlayerManager and sUnitExt registration, update and removal while comparing
one through four occupied seats. Correlate uPlayer and uCmc getters with actor
lifetimes. In an isolated trial, create one transient actor at the confirmed frame
boundary. Require one update per frame, unchanged canonical roster, no fifth-seat
array write, and complete teardown on warp and disconnect. Reject an allocation
that aliases a canonical seat.

### B. Parked Main Pawn

Record sPawnManager ownership, cPawnInfo identity and cAIActionInterfaceCmc scheduling
across a zone change. Track the owner's pawn independently of rented actors.
Test reversible AI, collision and targeting suppression while preserving progression
and the voice handle. Require the original identity and rewards after rebind,
disconnect and reload. Abort on duplicate registration.

### C. Ghost speaker

Correlate cPwnMsgArcManager and cPwnMsgLoadManager requests with rCmcMsgConfig,
cPlActCmcTalk and the final sSoundExt dispatch. Log line key, speaker, utterance,
thread and subtitle timing. Test a single granted line from the parked pawn,
suppress duplicate grants, then cancel during unload. Require one audible line
and matching subtitle without activating AI or replaying a stale handle.

### D. PreSaveSanitizer and Rift uploads

Trace sSave through serialization, file open, WriteFile, completion and replacement
for manual and automatic saves. Separate SteamRemoteStorage from Rift traffic by
following cOnlinePawnInfo, cNetStoragePawn and cNetPawnList to their submitters.
First prove a default-deny upload gate with a local sink and no external delivery.
Before serialization snapshot the canonical party, set the dirty marker and run
beginVanillaSaveWrite. Exclude ephemeral guests and restore parked pawn data.
Call endVanillaSaveWrite only on terminal success or failure. Test interrupted
writes, recovery and vanilla reload. Require zero guest records, correct local
progress and zero uploads. Keep co-op disabled until both gates are demonstrated.

### E. Steam P2P

Observe SteamAPI_Init, RunCallbacks and Shutdown ownership. Check interface
availability through the optional legacy binding. Start with loopback loss and
reorder tests, then use two consenting private lobby peers. Accept only roster
members with matching build and protocol. Verify disconnect, stale epoch rejection
and reconnect without duplicate callback pumps or shutting down the game's API.

### F. Enemy authority

Track sEnemyManager and sUnit spawn, despawn and ID reuse through a cell reload.
Map each lifetime to a host epoch and sequence. Compare two clients under delayed
damage and duplicate death events. Require host-only damage decisions, a single
reward per eligible owner, bounded correction and rejection of stale updates
after despawn or reconnect.
