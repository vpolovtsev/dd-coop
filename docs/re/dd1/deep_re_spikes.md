# DDDA Phase 1B probe guide

Offline x86 image at 00400000. SHA-256 19facc2642f79a09d14ce55eace5f228161f2f8bab60ec67eb3c6196cc6277b8.
Run python tools/dd1_re/deep_re_ddda.py from the repository root.
Addresses are hexadecimal VA/RVA. Add only the RVA to the loaded base. Offsets are in bytes.
VERIFIED STATIC covers checked instructions, raw tags and pointer values. Names for behavior,
native types, table boundaries and runtime identity are hypotheses. No live calls or writes were made.
Use read-only observation on a disposable offline profile. Stop on mismatched identity or unexpected persistence.

## Singleton loads

Counts measure distinct sites in bounded, straight-line scans. +0 is the vptr.
Sound and storage include the extension sizes. See the JSON for registers, call sites and bytes.

|Manager|Slot VA/RVA|8B / A1|Candidate offsets (sites)|
|---|---|---:|---|
|sPlayerManager|018FA4EC/014FA4EC|668 / 315|+0x99C (474), +0x9A0 (139), +0x0 (13), +0x9A4 (13), +0x9A8 (11)|
|sPawnManager|018FA4E8/014FA4E8|21 / 12|+0x1564 (9), +0x156C (4), +0x1574 (2), +0x1524 (1), +0x1544 (1)|
|sEnemyManager|018FA4B0/014FA4B0|115 / 41|+0x0 (26), +0x24 (14), +0x878 (8), +0x30 (7), +0x868 (2)|
|sUnit|018D09E0/014D09E0|703 / 23|+0x0 (63), +0x620 (12), +0x19F368 (2), +0x19F37C (1), +0x19F384 (1)|
|sSound|018D0BD8/014D0BD8|1267 / 647|+0x51578 (501), +0x0 (373), +0x51568 (99), +0x5157C (61), +0x51584 (18)|
|sSave|018FA4F8/014FA4F8|197 / 174|+0x20E719 (26), +0x20 (13), +0x20E72C (8), +0x21AFA4 (8), +0x21AFD6 (7)|
|sStorage|018FA518/014FA518|36 / 22|+0x648 (34), +0xA60 (4), +0x644 (2), +0x655 (2), +0x9E5 (2)|

## A. Player and pawn lifetime

**VERIFIED STATIC**

`0047EC30/0007EC30` selects player +0x99C for EAX=0 and +0x9A0/+0x9A4/+0x9A8 for 1..3. Other values return zero.
`0050165F/0010165F` and `0047EAFE/0007EAFE` pass uPlayer and uCmc descriptors to `00421FE0/00021FE0`.
`0050166E/0010166E` stores the player. `0047EB05/0007EB05` writes the indexed pawn pointer at +0x9A0 with stride 4.
`0047EB0C/0007EB0C` stores EDI at uCmc.mCmcId.
`0043D3D3/0003D3D3` copies the player pointer into uCmc.mpPlayer. `0043D4CF/0003D4CF` stops before +0x9AC.
`0047EC50/0007EC50` counts occupied entries in ESI and divides by that count at `0047ECF1/0007ECF1`. EAX returns the quotient.

**CANDIDATE — VERIFY IN LIVE SPIKE 1B**

Trace `0043D3A3/0003D3A3` to `0047EB30/0007EB30` (virtual +0x30 then clear), `0043D3B3/0003D3B3` to `0047EAE0/0007EAE0` (create), and bulk removal `0047EB50/0007EB50`.
Compare frame IDs and addresses with `00DB58B0/009B58B0` on one through four seats, warp and teardown.
Count non-null seats and compare ESI at `0047ECE7/0007ECE7`. No persistent count field was established.
Reject fifth-seat writes, aliasing or duplicate updates. Observe an extra actor only outside the canonical array.

## B. Parked Main Pawn and AI

**VERIFIED STATIC**

`0073D2CA/0033D2CA` tests sPawnManager +0x24 and loads +0x30. `005328DC/001328DC` tests byte +0x1564.
`0047A12F/0007A12F` installs the cRomPawnManager table before `0047A140/0007A140` stores the result at +0x1574.
`00473587/00073587` calls `0047B250/0007B250`, which copies edit data through `00787B70/00387B70` and uses +0x13E4.
`004735A8/000735A8` calls `0047C000/0007C000`. Neither proximity nor those fields establish main-pawn ownership.

**CANDIDATE — VERIFY IN LIVE SPIKE 1B**

Watch +0x1564/+0x156C/+0x1574 across hire, release, zone change and reload. Compare actor IDs with
Cmc1..3, cCmcInfo.mPawnType and mOnlinePawnInfo. Treat Cmc1 as the main-pawn hypothesis.
Compare actor slots 8, 16, 90 and 200 for per-frame cadence. AI slots 5 and 6 inspect the type and clear a flag respectively.
Log actual vptrs including derived AI tables. Require one consistent owner and unchanged rewards and voice after rebind.

### Virtual targets

Of 209 actor slots, 184 have identical targets and 25 differ. The actor types share uPlayerBase.
The AI table has 9 shared, 8 different and 6 unpaired targets against cAIActionInterface.
Indices are zero-based. The comparison stops before the next DTI-backed table or descriptor.
The JSON includes all slots. This table omits slots 0, 3 and 4 (teardown, reflection and type).

|Class|Table VA/RVA|Slots|
|---|---|---:|
|uCmc|015E8468/011E8468|209|
|uPlayer|015E90D0/011E90D0|209|
|uPlayerBase|015EA430/011EA430|209|
|cAIActionInterfaceCmc|01570F40/01170F40|23|
|cAIActionInterface|0156FF60/0116FF60|17|

|Slot|uCmc|uPlayer|
|---:|---|---|
|5|00B533B0/007533B0|00B55CF0/00755CF0|
|8|00B53650/00753650|00B55F20/00755F20|
|9|00B54050/00754050|00B56390/00756390|
|10|00B53FC0/00753FC0|00B56340/00756340|
|14|00B7F680/0077F680|00B56520/00756520|
|15|00B54060/00754060|00B56410/00756410|
|16|00B53710/00753710|00B55EF0/00755EF0|
|32|00B53480/00753480|00B59240/00759240|
|90|00B53760/00753760|00B55F30/00755F30|
|91|00B537C0/007537C0|00B55F40/00755F40|
|92|00B53FA0/00753FA0|00B55F60/00755F60|
|93|00B53FB0/00753FB0|00B56320/00756320|
|98|00B54250/00754250|00B79FC0/00779FC0|
|99|00B88000/00788000|00B55E80/00755E80|
|112|00B546E0/007546E0|008538A0/004538A0|
|113|00AAFDA0/006AFDA0|00853980/00453980|
|114|00B542D0/007542D0|005F35C0/001F35C0|
|115|00B54520/00754520|00B564F0/007564F0|
|136|00B539F0/007539F0|00B564E0/007564E0|
|199|00BAE6A0/007AE6A0|00B61270/00761270|
|200|00B537D0/007537D0|00B6AEA0/0076AEA0|
|202|00B53A00/00753A00|00422080/00022080|

cAIActionInterfaceCmc probe slots 5 at 00540CB0/00140CB0, 6 at 00540E30/00140E30, 7 at 0054AA10/0014AA10, 10 at 00541320/00141320, 15 at 00541790/00141790, 17 at 00565E30/00165E30, 21 at 0054AA00/0014AA00, 22 at 0054AA40/0014AA40.

cPlActCmcTalk probe slots 11 at 00AC51A0/006C51A0, 13 at 00AC4F40/006C4F40.

## C. 3P/4P voice and chatter

**VERIFIED STATIC**

sGameSys publishes at `004384CF/000384CF` into `018FA4BC/014FA4BC`. Its slot 3 loop `0043A3D6/0003A3D6` uses the Cmc1..3 names at `0187518C/0147518C`.
The three records begin at +0xA7EC0/+0xA9520/+0xAAB80, stride 0x1660. cCmcInfo derives from cPlayerInfo.
The raw tags for cPlayerInfo.mVoiceType (+0x294) and mVoicePitch (+0x298) are 6 and 10.
`004382AD/000382AD` installs cPwnMsgArcManager at +0xAC60C. `0043D10D/0003D10D` and `005014C9/001014C9` pass that member to `0078B760/0038B760` and `0078B9C0/0038B9C0`.
The first reads +0x294 at `0078B87B/0038B87B`, `0078B8D5/0038B8D5` and `0078B929/0038B929`. `0043C423/0003C423` installs cPwnMsgLoadManager.
The loop at `0043C38E/0003C38E` and `0043C465/0003C465` places each pointer at Cmc record +0x1658 (0xA86AC + 0xE6C - 0xA7EC0).
`00457B76/00057B76` pushes rCmcMsgConfig. `0054C096/0014C096` and `0054C169/0014C169` test cPlActCmcTalk via `00403790/00003790`.

**CANDIDATE — VERIFY IN LIVE SPIKE 1B**

Test the u32 voice type, s32 pitch and u8 saved voice hypotheses independently.
Follow the uCmc check `006A29FC/002A29FC` through `006A2A45/002A2A45` ([actor+0x3DEC]->+0x298), sSound load and `006A2A5D/002A2A5D` to `004AFF60/000AFF60`.
The pawn branch `004B002B/000B002B` reads the ID byte, then `004B0041/000B0041` calls `004B0050/000B0050`. Compare `004B0188/000B0188` and `004B01A6/000B01A6` with
`004B01BD/000B01BD` to `004B08E0/000B08E0` (clamp +/-1200) and `004B090C/000B090C` to `00DD3A00/009D3A00`.
Correlate one 3P and one 4P line with talk slots 11/13, speaker ID, message, pitch, subtitle and cancellation.
These separate paths do not prove one end-to-end utterance. Require one audible grant per key and no replay after unload.

## D. PreSaveSanitizer and Rift isolation

**VERIFIED STATIC**

`004988E9/000988E9` walks seats before `00498957/00098957` calls `00498C20/00098C20`. One arm calls `004964C0/000964C0` at `00498CD0/00098CD0` and `00498CDF/00098CDF`
with sSave+0x105440 and +0x50. `004964F0/000964F0` passes +8 to `004911B0/000911B0`.
`004911FF/000911FF` calls `00447A40/00047A40` three times, advancing output +0x14E8 per record at `00491204/00091204`.
`00447A40/00047A40` indexes game-system +0xA7EC0 by 0x1660. `00447AC2/00047AC2` pairs online source +0x1550 with destination +0x13E4.
`00787BA9/00387BA9` copies the +0x29 voice byte. Other arms in `00498C20/00098C20` can bypass this loop.
`004998BB/000998BB` and `004B7B50/000B7B50` pass the +0x21B0E4 buffer and +0x40 object to `0040FBD0/0000FBD0`.
`0040FC19/0000FC19` references Savedata[Crunch]. `0040FC33/0000FC33` sets up a worker with size 0x80000.
Its slot 5 `0040FAA0/0000FAA0` calls `0040F6E0/0000F6E0` at `0040FAD7/0000FAD7` and writes status and a flag at `0040FAE9/0000FAE9`.
`004B84C7/000B84C7` polls the same globals before storage dispatch.

**CANDIDATE — VERIFY IN LIVE SPIKE 1B**

Observe before `00498957/00098957`, `004B7955/000B7955` and `004B7B14/000B7B14`. Include `004964C0/000964C0` callers `004987B0/000987B0`, `00498BFD/00098BFD`, `004997A7/000997A7` and `004997FC/000997FC`.
Use `0040FBD0/0000FBD0` as a second checkpoint before worker handoff. Compare manual +0x6E0 and base +0x105AD0 arrays
with the canonical roster, including parked progress. Trace manual, automatic, checkpoint, failure and cancellation separately.
Keep beginVanillaSaveWrite before any snapshot and endVanillaSaveWrite after terminal completion only once coverage is proven.
Keep co-op disabled until reload excludes guests and the independent upload test shows zero external delivery.

Derived sSave offsets include +0x40, branch, +8 and +0x688.
Each record carries mEdit.mVoice at +0x2D.

|Branch|Cmc1|Cmc2|Cmc3|
|---|---|---|---|
|Manual|0x6E0|0x1BC8|0x30B0|
|Base|0x105AD0|0x106FB8|0x1084A0|

**Storage.** The first three DDDA.sav pushes feed +0x28, +0x30 and +4. The two later pushes are at `004B8493/000B8493` and `004B878D/000B878D`.
Trace +0x9E6 at `004B848D/000B848D` and `004B7E1E/000B7E1E` into +0x4C8 at `004B7E5F/000B7E5F`.
`004B84EE/000B84EE` calls `004B7DE0/000B7DE0`. State 3 reaches `004B7E7B/000B7E7B`, taking [ESI+0x568] and [ESI+0x824] into the call `004B7E8A/000B7E8A` to `004B7390/000B7390`.
At `004B73BE/000B73BE` record ECX, filename, buffer, byte count and result. The next +4 call `004B73EA/000B73EA` compares its return with EDI.
Check for readback and compare `00DA3974/009A3974` independently. A slot-zero call alone proves neither save ownership nor completion.

**Rift.** `0073845C/0033845C` selects `00469AB0/00069AB0` via `004691B0/000691B0`, which stores the callback at +0x58F4+12*i.
`00469B11/00069B11` stores cNetStoragePawn at +0x4F0. `00469B34/00069B34` calls `00C9E700/0089E700`. `00C9E77C/0089E77C` invokes `00447AE0/00047AE0` on payload+8,
sourcing the fixed first Cmc record. `00C9EB8E/0089EB8E` calls `00C9EDD0/0089EDD0`. Compare the alternate `00469F64/00069F64` to `00C9ECB0/0089ECB0`.
`0047A0F2/0007A0F2` queues `0046B940/0006B940` separately, with cNetPawnList at +0x51C after `0046B97A/0006B97A`.
cPawnInfo has a self-referential registration parent argument and no established submitter.

**Isolated probe.** Use a disposable offline profile and local sink with external delivery disabled.
Observe the queue before `00738461/00338461`, payload creation before `00469B34/00069B34` and the write matching mLastUploadPawnLevel at `0046D47E/0006D47E`.
Test `0046D4F2/0006D4F2` to `010035B0/00C035B0` as a separate submit lead. Require payload correlation and distinguish listing, retrieval and upload.
No proven terminal Rift gate or link from Steam storage to Rift. Do not rely on a single callback to block traffic.

### SteamRemoteStorage dispatches

|Getter VA/RVA|Virtual call VA/RVA|Offset|Source|
|---|---|---|---|
|004B7D49/000B7D49|004B7D6A/000B7D6A|0x4|IAT|
|00DA2C23/009A2C23|00DA2C41/009A2C41|0x4|IAT|
|00DA3196/009A3196|00DA31BB/009A31BB|0x60|IAT|
|00DA328F/009A328F|00DA32AC/009A32AC|0x54|IAT|
|00DA3BAE/009A3BAE|00DA3BC2/009A3BC2|0x10|IAT|
|004B72C0/000B72C0|004B72CE/000B72CE|0x28|register, DDDA.sav|
|004B72DD/000B72DD|004B72EB/000B72EB|0x30|register, DDDA.sav|
|004B7305/000B7305|004B7315/000B7315|0x4|register, DDDA.sav|
|004B7319/000B7319|004B7322/000B7322|0x48|register|
|004B7328/000B7328|004B7331/000B7331|0x4C|register|
|004B7399/000B7399|004B73BE/000B73BE|0x0|register|
|004B73D6/000B73D6|004B73EA/000B73EA|0x4|register|
|00DA395B/009A395B|00DA3974/009A3974|0x0|register|
|00DA3993/009A3993|00DA399F/009A399F|0x4|register|

The only direct CreateFileW call opens CONOUT$ via `01309AA3/00F09AA3`. MtFile and MtFileEx slot 10 at `00D0D920/0090D920` and `00D0DBF0/0090DBF0` pass a handle from +4.
Filter WriteFile by handle and path.
No direct file site proves a save. The JSON includes surrounding bytes.

- CreateFileW at 01309AB6/00F09AB6.
- CreateFileA at 01308166/00F08166.
- WriteFile at 00D0D941/0090D941, 00D0DC1A/0090DC1A, 012F9D2C/00EF9D2C, 01303F4B/00F03F4B, 01303FA4/00F03FA4, 01304112/00F04112, 013041EC/00F041EC, 013042ED/00F042ED, 01304344/00F04344.

## E. Steam lifecycle

**VERIFIED STATIC**

`00407A20/00007A20` enters SteamAPI_Init, `0041DDF0/0001DDF0` calls SteamAPI_RunCallbacks and `00407AB9/00007AB9` / `00407AE8/00007AE8` call SteamAPI_Shutdown.
The parsed Steam imports expose no named P2P getter.

**CANDIDATE — VERIFY IN LIVE SPIKE 1B**

Record owning thread, callback cadence and shutdown order. Test interface availability separately.
Use loopback loss and reconnect tests. Require one callback pump, matching roster and rejection of stale epochs.

## F. Enemy authority and climbing

**VERIFIED STATIC**

`00487BA0/00087BA0` checks sEnemyManager +0x24, indexes [+0x30] by four and calls slot 4 before comparing with uEnemy DTI+4.
`004C7A0B/000C7A0B` calls `00433E00/00033E00`, which loads the same DTI member. `004A641B/000A641B` dispatches via vptr+0x30 to the shared list search `004BA630/000BA630`.
`004CC522/000CC522` pushes uCnsJointExBigEnemy DTI. `004CC56A/000CC56A` installs the table and `004CC584/000CC584` initializes +0x68/+0x6C to -1.
`008C3AF3/004C3AF3` is a vptr store inside slot 0. Exclude it from creation counts.

**CANDIDATE — VERIFY IN LIVE SPIKE 1B**

Watch list insertions and removals alongside joint slot 8 at `0112EE40/00D2EE40` (tests +0x54).
Compare mount, joint switch, release, death and reload. Track host epoch, actor pointer, joint lifetime and ID reuse.
The sentinels alone cannot identify bone IDs. Require single rewards and reject late events for recycled actors.

Joint DTI 01996818/01596818, size 0xB0, table 015A2CF8/011A2CF8. Ten of eleven vptr stores have a nearby push of the matching DTI.

## Reflection evidence

The matched slot 3 routine saves ECX, builds a name/tag/receiver/address record and calls
004027A0/000027A0 or its inline equivalent using 00CF73F0/008F73F0. Slot 4 returns the owning DTI.
The table lists the name-store instruction. Raw tags are verified, type hints are candidates.
mMaxHp was absent from the ASCII scan. mHpMax is present. The grass and camera fields below
give no evidence for an online gate or pawn dialogue. The JSON retains unresolved operands.

|Owner|Field|Offset|Raw tag|Slot 3 VA/RVA|Name store VA/RVA|
|---|---|---:|---:|---|---|
|cStageLowMdl|mAreaNo|0x24|0x6|00C59E00/00859E00|00C59E5F/00859E5F|
|sSave::saveDataAll|mClearSaveData|0x313AC8|0x3|0048C560/0008C560|0048C804/0008C804|
|sSave::saveDataAllDA|mClearSaveData|0x20E6D8|0x3|00496EF0/00096EF0|00497159/00097159|
|sSave::systemData|mClearSaveData|0xC868|0x3|00497B60/00097B60|00497FA8/00097FA8|
|sSave::playerEditAndParam|mCmc|0x688|0x200001|004910C0/000910C0|0049111F/0009111F|
|cNetStoragePawn::cSaveData|mCmc|0x8|0x1|00C9F3C0/0089F3C0|00C9F3DD/0089F3DD|
|cFSMOrder::cFSMOrderParamCmcMessage|mCmcId|0x8|0xA|005C62A0/001C62A0|005C6306/001C6306|
|uCmc|mCmcId|0x5854|0xA|00B53490/00753490|00B534F2/007534F2|
|sSetManager::cSaveUnitData|mHp|0x20|0xC|00489B20/00089B20|00489CD4/00089CD4|
|cPlayerInfo|mHp|0x29C|0xC|0077D980/0037D980|0077F04F/0037F04F|
|cSAVE_DATA_PARAM|mHp|0x188|0xC|00785790/00385790|00785D46/00385D46|
|rOmList::cParam|mHp|0x34|0xC|00CD3FB0/008D3FB0|00CD40C9/008D40C9|
|cPlayerInfo|mHpMax|0x2A0|0xC|0077D980/0037D980|0077F08D/0037F08D|
|cSAVE_DATA_PARAM|mHpMax|0x18C|0xC|00785790/00385790|00785D95/00385D95|
|cPlayerInfo|mHpMaxWhite|0x2A4|0xC|0077D980/0037D980|0077F0CF/0037F0CF|
|cSAVE_DATA_PARAM|mHpMaxWhite|0x190|0xC|00785790/00385790|00785DDB/00385DDB|
|cFSMOrder::cFSMOrderParamJumpArea|mJumpStageNo|0x4|0x6|005BC800/001BC800|005BC823/001BC823|
|sGameSys|mLastUploadPawnLevel|0x9E43C|0xA|004398D0/000398D0|00439EB0/00039EB0|
|sSave::networkGameData|mLastUploadPawnLevel|0x1CB08|0xA|0048E620/0008E620|0048EBEE/0008EBEE|
|sGameSys::cTalkHistory|mMsgNo|0x8|0x200006|0044CF10/0004CF10|0044CF70/0004CF70|
|rGrass2|mOnlineMode|0x69|0x10003|00E2DCF0/00A2DCF0|00E2DD0E/00A2DD0E|
|cPawnHistoryInfo|mOnlinePawnInfo|0x58|0x1|0077BAC0/0037BAC0|0077BB1C/0037BB1C|
|cCmcInfo|mOnlinePawnInfo|0x1550|0x1|007836C0/003836C0|00784204/00384204|
|cSAVE_DATA_CMC|mOnlinePawnInfo|0x13E4|0x1|00787F30/00387F30|00788AAA/00388AAA|
|sGameSys::cSpeakerHistory|mPawnID|0x6|0x200004|0044CBE0/0004CBE0|0044CC3C/0004CC3C|
|cAISensorTargetStageAction|mPawnID|0x100|0xA|005B3930/001B3930|005B3995/001B3995|
|cCmcInfo|mPawnType|0x7F4|0xA|007836C0/003836C0|00783728/00383728|
|cSAVE_DATA_CMC|mPawnType|0x13DC|0xA|00787F30/00387F30|00788A26/00388A26|
|sSave::playerData|mPlCmcEditAndParam|0x8|0x1|004961A0/000961A0|004961BD/000961BD|
|sSave::saveDataAll|mPlayerDataBase|0x105400|0x1|0048C560/0008C560|0048C63D/0008C63D|
|sSave::saveDataAllDA|mPlayerDataBase|0x105400|0x1|00496EF0/00096EF0|00496FCD/00096FCD|
|sSave::saveDataAll|mPlayerDataManual|0x10|0x1|0048C560/0008C560|0048C5FF/0008C5FF|
|sSave::saveDataAllDA|mPlayerDataManual|0x10|0x1|00496EF0/00096EF0|00496F8F/00096F8F|
|sGameSys|mPwnMsgArcMgr|0xAC60C|0x1|004398D0/000398D0|0043A561/0003A561|
|sSave|mSaveDataAll|0x40|0x1|00498410/00098410|00498469/00098469|
|sSave::playerGameData|mSpeakerHistory|0xBD110|0x1|00491F20/00091F20|00492F3E/00092F3E|
|cPlayerInfo|mStamina|0x2A8|0xC|0077D980/0037D980|0077F104/0037F104|
|cSAVE_DATA_PARAM|mStamina|0x194|0xC|00785790/00385790|00785E19/00385E19|
|cPlStamina|mStamina|0x4|0xC|00CD6B20/008D6B20|00CD6B3D/008D6B3D|
|sSave::playerGameData|mTalkChkInterval|0xB57CC|0xC|00491F20/00091F20|004932F6/000932F6|
|sSave::playerGameData|mTalkHistory|0xBD288|0x200001|00491F20/00091F20|00492F7C/00092F7C|
|rFollowCameraParam|mTalkPreset|0xB8|0x1|00CB9B80/008B9B80|00CB9EF6/008B9EF6|
|sGameSys|mTalkReqTimer|0x5C|0xC|004398D0/000398D0|00439D27/00039D27|
|cSAVE_DATA_EDIT|mVoice|0x29|0x4|00787010/00387010|0078712D/0038712D|
|cPlayerInfo|mVoicePitch|0x298|0xA|0077D980/0037D980|0077EF4D/0037EF4D|
|cPlayerInfo|mVoiceType|0x294|0x6|0077D980/0037D980|0077EF0F/0037EF0F|
|uCmc|mpPlayer|0x585C|0x2|00B53490/00753490|00B53530/00753530|
