# Dragon's Dogma 2 (v4.2.0.0) Live-Verified TDB API Map

Source: `docs/re/dd2/live_dumps/dd2_coop_native_signatures.txt` (37 types captured read-only from live `DD2.exe`, SHA-256 `60666c7fab078b3bb3f83c1d5784e599e0b2088a23d0199a7bb9a428c4bff84a`).

## Summary Table

| Type | Found | Managed Singleton | Fields | Methods | Size |
|---|---:|---:|---:|---:|---:|
| `app.PawnManager` | yes | yes | 147 | 390 | 0x378 |
| `app.StrayPawnManager` | yes | yes | 32 | 39 | 0x110 |
| `app.CharacterManager` | yes | yes | 93 | 234 | 0x290 |
| `app.Character` | yes | no | 500 | 1022 | 0xD70 |
| `app.CharacterEditManager` | yes | yes | 578 | 692 | 0x1138 |
| `app.CharacterParameterHolder` | yes | yes | 1 | 4 | 0x18 |
| `app.CharacterListHolder` | yes | yes | 7 | 14 | 0x38 |
| `app.EquipmentManager` | yes | yes | 3 | 21 | 0x28 |
| `app.FormationManager` | yes | yes | 9 | 22 | 0x58 |
| `app.PartyTaskController` | yes | no | 1 | 4 | 0x58 |
| `app.PartyReviveAction` | yes | no | 2 | 6 | 0x38 |
| `app.PossessionManager` | yes | no | 8 | 12 | 0x38 |
| `app.AIManager` | yes | yes | 4 | 6 | 0x30 |
| `app.AISituationManager` | yes | yes | 21 | 64 | 0xA0 |
| `app.EnemyManager` | yes | yes | 49 | 95 | 0x158 |
| `app.MonsterManager` | yes | yes | 26 | 41 | 0xE0 |
| `app.BattleManager` | yes | yes | 78 | 123 | 0xF8 |
| `app.HateManager` | yes | yes | 17 | 20 | 0x60 |
| `app.HitManager` | yes | yes | 12 | 27 | 0x58 |
| `app.TalkManager` | yes | yes | 22 | 90 | 0xA0 |
| `app.TalkEventManager` | yes | yes | 95 | 220 | 0x240 |
| `app.SoundVoiceManager` | yes | yes | 77 | 203 | 0x200 |
| `app.SoundManagerApp` | yes | yes | 70 | 144 | 0x150 |
| `app.SoundSpaceManager` | yes | yes | 117 | 149 | 0x1E0 |
| `app.MessageManager` | yes | yes | 6 | 29 | 0x28 |
| `app.GuiManager` | yes | yes | 505 | 1363 | 0xCB0 |
| `app.PawnTalkSettings` | yes | no | 103 | 104 | 0x258 |
| `app.SaveDataManager` | yes | yes | 18 | 43 | 0x98 |
| `app.RimStoneManager` | yes | yes | 15 | 41 | 0x90 |
| `app.OnlinePawnCacheManager` | yes | no | 13 | 31 | 0x68 |
| `app.NetworkManager` | yes | yes | 25 | 129 | 0xB8 |
| `app.NetworkModeController` | yes | no | 1 | 8 | 0x58 |
| `app.ItemManager` | yes | yes | 481 | 985 | 0x478 |
| `app.QuestManager` | yes | yes | 138 | 235 | 0x348 |
| `app.SuddenQuestManager` | yes | yes | 16 | 37 | 0x80 |
| `app.TimeManager` | yes | yes | 52 | 92 | 0xA8 |
| `app.WeatherManager` | yes | yes | 72 | 131 | 0x1B8 |

## `app.PawnManager` (managed=True, parent=`app.AppSingleton`1<app.PawnManager>`)
### Key Fields
- `static app.AIKeyLocation[] Qu040060PawnStandbyKeyLocation offset_base=0x10 offset_ptr=0x0`
- `System.Collections.Generic.Dictionary`2<app.UniqueID,app.GenerateInfo.GenerateInfoContainer> <NPCGenerateInfoContainers>k__BackingField offset_base=0x10 offset_ptr=0x0`
- `app.PawnBattleController <BattleController>k__BackingField offset_base=0x20 offset_ptr=0x10`
- `app.PawnFavorabilityData <FavorabilityData>k__BackingField offset_base=0x48 offset_ptr=0x38`
- `System.Int32 <SubPawnNum>k__BackingField offset_base=0x33c offset_ptr=0x32c`
- `app.goalplanning.PartyAIGoalPlanning <PartyGoalPlanningMetaAI>k__BackingField offset_base=0x50 offset_ptr=0x40`
- `app.AISituationGenerateParameter <PartySituation>k__BackingField offset_base=0x58 offset_ptr=0x48`
- `System.Boolean <IsLoadPawnData>k__BackingField offset_base=0x357 offset_ptr=0x347`
- `System.Boolean <IsPawnWarpToNRD>k__BackingField offset_base=0x35a offset_ptr=0x34a`
- `System.Boolean <IsBetrayalPawn>k__BackingField offset_base=0x354 offset_ptr=0x344`
- `System.Boolean <IsStatusBetrayalPawn>k__BackingField offset_base=0x356 offset_ptr=0x346`
- `app.PawnHelpController <PawnHelpController>k__BackingField offset_base=0x60 offset_ptr=0x50`
- `app.PawnOrderTargetController <PawnOrderTargetController>k__BackingField offset_base=0x68 offset_ptr=0x58`
- `app.PawnViewTaskController <PawnViewTaskController>k__BackingField offset_base=0x70 offset_ptr=0x60`
- `app.PawnFallCatchPathCalculator <PawnFallCatchPathCalculator>k__BackingField offset_base=0x78 offset_ptr=0x68`
- `app.PawnSwitchInteractGimmickController <PawnSwitchInteractGimmickController>k__BackingField offset_base=0x80 offset_ptr=0x70`
- `System.Collections.Generic.Dictionary`2<app.PawnManager.PawnID,app.PawnCoopGimmickController> <PawnCoopControllerDict>k__BackingField offset_base=0x88 offset_ptr=0x78`
- `System.Boolean CheckOnGuidanceImpossibleDifferentArea offset_base=0x360 offset_ptr=0x350`
- `System.Int32 PawnAIModuleThinkLimit offset_base=0x320 offset_ptr=0x310`
- `app.PawnManager.Gm81_046SideEnum <ContactNRDGm81_046WaitAreaSide>k__BackingField offset_base=0x324 offset_ptr=0x314`
- `app.PawnManager.Gm81_046SideEnum _HitContactNRDGm81_046WaitAreaSide offset_base=0x32c offset_ptr=0x31c`
- `System.Boolean <IsPawnDontCancelJumpActionPointTask>k__BackingField offset_base=0x351 offset_ptr=0x341`
- `System.Single PawnLostTime offset_base=0x338 offset_ptr=0x328`
- `System.Action`1<app.Character> InitPawn offset_base=0xb8 offset_ptr=0xa8`
### Key Methods
- `System.Collections.Generic.List`1<app.Character> get_PawnCharacterList()`
- `System.Collections.Generic.List`1<app.Character> get_AlivePawnCharacterList()`
- `System.Collections.Generic.List`1<app.Pawn> get_PartyPawnList()`
- `app.Pawn get_MainPawn()`
- `System.Collections.Generic.List`1<app.CharacterID> get_SavedPartyPawnList()`
- `System.Collections.Generic.List`1<app.PawnManager.PawnMapInfo> get_PawnMapInfoList()`
- `System.Collections.Generic.Dictionary`2<app.UniqueID,app.GenerateInfo.GenerateInfoContainer> get_NPCGenerateInfoContainers()`
- `System.Void set_NPCGenerateInfoContainers(System.Collections.Generic.Dictionary`2<app.UniqueID,app.GenerateInfo.GenerateInfoContainer>)`
- `app.PawnAIData get_AIData()`
- `app.PawnAIDataContents0014 get_AIDataContents0014()`
- `app.PawnAIDataNRD get_AIDataNRD()`
- `app.PawnBattleController get_BattleController()`
- `System.Void set_BattleController(app.PawnBattleController)`
- `app.PawnFavorabilityData get_FavorabilityData()`
- `System.Void set_FavorabilityData(app.PawnFavorabilityData)`
- `System.Int32 get_SubPawnNum()`
- `System.Void set_SubPawnNum(System.Int32)`
- `System.Boolean get_IsStandbyOnlySubPawn()`
- `System.Boolean get_IsBreakawayMainPawn()`
- `app.goalplanning.PartyAIGoalPlanning get_PartyGoalPlanningMetaAI()`
- `System.Void set_PartyGoalPlanningMetaAI(app.goalplanning.PartyAIGoalPlanning)`
- `System.Double get_LastLostMainPawnTime()`
- `System.Double get_LastLostSubPawnTime()`
- `app.AISituationGenerateParameter get_PartySituation()`
- `System.Void set_PartySituation(app.AISituationGenerateParameter)`
- `System.Boolean get_IsLoadPawnData()`
- `System.Void set_IsLoadPawnData(System.Boolean)`
- `System.Boolean get_IsPawnWarpToNRD()`
- `System.Void set_IsPawnWarpToNRD(System.Boolean)`
- `System.Boolean get_IsBetrayalPawn()`
- `System.Void set_IsBetrayalPawn(System.Boolean)`
- `System.Boolean get_IsStatusBetrayalPawn()`
- `System.Void set_IsStatusBetrayalPawn(System.Boolean)`
- `app.PawnHelpController get_PawnHelpController()`
- `System.Void set_PawnHelpController(app.PawnHelpController)`
- `app.PawnOrderTargetController get_PawnOrderTargetController()`

## `app.CharacterManager` (managed=True, parent=`app.AppSingleton`1<app.CharacterManager>`)
### Key Fields
- `static System.Int32 MaxPlayerInstanceRequestID offset_base=0x10 offset_ptr=0x0`
- `static System.Int32 MaxPawnInstanceRequestID offset_base=0x10 offset_ptr=0x0`
- `static System.Int32 MaxEnemyInstanceRequestID offset_base=0x10 offset_ptr=0x0`
- `app.Character <ManualPlayer>k__BackingField offset_base=0x160 offset_ptr=0x150`
- `app.Human <ManualPlayerHuman>k__BackingField offset_base=0x20 offset_ptr=0x10`
- `app.Player <ManualPlayerPlayer>k__BackingField offset_base=0x28 offset_ptr=0x18`
- `System.Guid <PartyGenerateGuid>k__BackingField offset_base=0x70 offset_ptr=0x60`
- `app.CharacterManager.PartyGuid <PartyMemberGuid>k__BackingField offset_base=0x80 offset_ptr=0x70`
- `app.CharacterCommonDamageParameter <CharacterCommonDamageParam>k__BackingField offset_base=0x88 offset_ptr=0x78`
- `app.DefaultCharacterStatusParameterTable <DefaultCharaStatusParamTable>k__BackingField offset_base=0xa8 offset_ptr=0x98`
- `app.CustomCharacterStatusParameter <CustomCharaStatusParam>k__BackingField offset_base=0xb0 offset_ptr=0xa0`
- `app.CustomCharacterStatusParameter <CustomCharaStatusParamContents0014>k__BackingField offset_base=0xb8 offset_ptr=0xa8`
- `app.CharaHostileMatrixTable <CharaHostileMatrixTable>k__BackingField offset_base=0xd8 offset_ptr=0xc8`
- `app.CharacterExperiencePointsTable <CharacterExperiencePointsTable>k__BackingField offset_base=0xe0 offset_ptr=0xd0`
- `app.HumanEnemyThinkTableDataList <HumanEnemyThinkTableDataList>k__BackingField offset_base=0xf0 offset_ptr=0xe0`
- `app.HumanEnemyManager.HumanCombatSharedData <HumanCombatSharedData>k__BackingField offset_base=0xf8 offset_ptr=0xe8`
- `app.CharacterRotationData <RotationData>k__BackingField offset_base=0x100 offset_ptr=0xf0`
- `app.HumanEnemySkillSetData <HumanEnemySkillSetData>k__BackingField offset_base=0x108 offset_ptr=0xf8`
- `app.CharacterPosRotAdjusterUpdater <PosRotAdjusterUpdater>k__BackingField offset_base=0x128 offset_ptr=0x118`
- `app.PlayerStartEquipmentParameter <PLStartEquipParam>k__BackingField offset_base=0x140 offset_ptr=0x130`
- `System.Func`2<app.CharacterID,System.Nullable`1<app.Character.PauseType>> CalcPauseTypeOfReadyCharaHandler offset_base=0x178 offset_ptr=0x168`
- `app.PlayerStatusCalculatorHolder <PlayerStatusCalculatorHolder>k__BackingField offset_base=0x180 offset_ptr=0x170`
- `app.PlayerStartEquipmentParameter.StartStatus EquipmentStartStatus offset_base=0x278 offset_ptr=0x268`
- `app.Character.JobEnum InitPlayerJob offset_base=0x260 offset_ptr=0x250`
### Key Methods
- `app.Character get_ManualPlayer()`
- `System.Void set_ManualPlayer(app.Character)`
- `app.Human get_ManualPlayerHuman()`
- `System.Void set_ManualPlayerHuman(app.Human)`
- `app.Player get_ManualPlayerPlayer()`
- `System.Void set_ManualPlayerPlayer(app.Player)`
- `app.AIMetaController get_CacheAIMetaController()`
- `app.DictionaryCatalog`2<System.UInt32,app.DecisionPack> get_DecisionPackCatalog()`
- `app.DictionaryCatalog`2<System.UInt32,app.AISituationTaskEntity> get_AISituationTaskEntityCatalog()`
- `app.SlopeParameter get_SlopeParam()`
- `app.WetParameter get_WetParam()`
- `app.ObjectClimberParameter get_ObjectClimberParam()`
- `app.HumanParameter get_HumanParam()`
- `via.physics.CollisionFilterResourceHolder get_IKFilterOnObjectCollision()`
- `app.HumanStaminaParameter get_StaminaParam()`
- `app.HumanActionParameter get_HumanActionParam()`
- `System.Guid get_PartyGenerateGuid()`
- `System.Void set_PartyGenerateGuid(System.Guid)`
- `app.CharacterManager.PartyGuid get_PartyMemberGuid()`
- `System.Void set_PartyMemberGuid(app.CharacterManager.PartyGuid)`
- `app.CharacterCommonDamageParameter get_CharacterCommonDamageParam()`
- `System.Void set_CharacterCommonDamageParam(app.CharacterCommonDamageParameter)`
- `app.RagdollDamageReactionData get_CommonRagdollDamageReactionParam()`
- `app.BalanceSettingParameter get_BalanceSettingParam()`
- `app.SlopeBalanceSettingParameter get_SlopeBalanceSettingParam()`
- `app.DefaultCharacterStatusParameterTable get_DefaultCharaStatusParamTable()`
- `System.Void set_DefaultCharaStatusParamTable(app.DefaultCharacterStatusParameterTable)`
- `app.CustomCharacterStatusParameter get_CustomCharaStatusParam()`
- `System.Void set_CustomCharaStatusParam(app.CustomCharacterStatusParameter)`
- `app.CustomCharacterStatusParameter get_CustomCharaStatusParamContents0014()`
- `System.Void set_CustomCharaStatusParamContents0014(app.CustomCharacterStatusParameter)`
- `app.DamageReactionLevelConvertData get_DamageReactionLevelConvData()`
- `app.HostileRelationshipAdjustCommonData get_HostileRelationshipAdjustCommonData()`
- `app.BattleStateCommonData get_BattleStateCommonData()`
- `app.CharaHostileMatrixTable get_CharaHostileMatrixTable()`
- `System.Void set_CharaHostileMatrixTable(app.CharaHostileMatrixTable)`

## `app.Character` (managed=False, parent=`via.Behavior`)
### Key Fields
- `app.ActionManager <ActionManager>k__BackingField offset_base=0x860 offset_ptr=0x810`
- `app.ContextHolder <Context>k__BackingField offset_base=0x868 offset_ptr=0x818`
- `via.motion.Motion <Motion>k__BackingField offset_base=0x870 offset_ptr=0x820`
- `via.motion.TreeLayer FullBodyLayer offset_base=0x888 offset_ptr=0x838`
- `via.motion.TreeLayer UpperBodyLayer offset_base=0x8d8 offset_ptr=0x888`
- `app.NavigationAI <NavigationAI>k__BackingField offset_base=0xb50 offset_ptr=0xb00`
- `via.physics.RequestSetCollider <RequestSet>k__BackingField offset_base=0x138 offset_ptr=0xe8`
- `app.HitController <Hit>k__BackingField offset_base=0x148 offset_ptr=0xf8`
- `app.AdjustTerrain <AdjustTerrain>k__BackingField offset_base=0x150 offset_ptr=0x100`
- `app.AIDecisionMaker <AIDecisionMaker>k__BackingField offset_base=0x168 offset_ptr=0x118`
- `app.AIBlackBoardController <AIBlackBoardController>k__BackingField offset_base=0x170 offset_ptr=0x120`
- `app.AISituationAgent <AISituationAgent>k__BackingField offset_base=0x178 offset_ptr=0x128`
- `app.WwiseContainerApp <WwiseContainer>k__BackingField offset_base=0x1f0 offset_ptr=0x1a0`
- `app.CharacterCommonActionSelector <CommonActionSelector>k__BackingField offset_base=0x228 offset_ptr=0x1d8`
- `app.LocomotionController <LocomotionCtrl>k__BackingField offset_base=0x240 offset_ptr=0x1f0`
- `app.ReactionToObstacleRequester <ReactionToObstacleRequester>k__BackingField offset_base=0x248 offset_ptr=0x1f8`
- `app.CharacterJointConstraintsLODProcessor <JointConstraintsLOD>k__BackingField offset_base=0x268 offset_ptr=0x218`
- `System.Single <MotionUpdateIntervalFrameByLODProcessor>k__BackingField offset_base=0xc18 offset_ptr=0xbc8`
- `app.CharacterMeshVisibleToggler <MeshVisibleToggler>k__BackingField offset_base=0x280 offset_ptr=0x230`
- `app.Accessor_CharacterMotionVariables <MotionVariables>k__BackingField offset_base=0x290 offset_ptr=0x240`
- `app.MotionSpeedCtrl <MotionSpeedCtrl>k__BackingField offset_base=0x298 offset_ptr=0x248`
- `app.AISituationEntity <AISituation>k__BackingField offset_base=0x2a0 offset_ptr=0x250`
- `app.MotionPrivateLayer <MotionPrivateLayer>k__BackingField offset_base=0x2c0 offset_ptr=0x270`
- `app.ObjectClimber <ClimbCtrl>k__BackingField offset_base=0x2d0 offset_ptr=0x280`
### Key Methods
- `app.ActionManager get_ActionManager()`
- `System.Void set_ActionManager(app.ActionManager)`
- `app.ContextHolder get_Context()`
- `System.Void set_Context(app.ContextHolder)`
- `via.motion.Motion get_Motion()`
- `System.Void set_Motion(via.motion.Motion)`
- `app.NavigationAI get_NavigationAI()`
- `System.Void set_NavigationAI(app.NavigationAI)`
- `via.physics.RequestSetCollider get_RequestSet()`
- `System.Void set_RequestSet(via.physics.RequestSetCollider)`
- `app.HitController get_Hit()`
- `System.Void set_Hit(app.HitController)`
- `app.AdjustTerrain get_AdjustTerrain()`
- `System.Void set_AdjustTerrain(app.AdjustTerrain)`
- `app.AIDecisionMaker get_AIDecisionMaker()`
- `System.Void set_AIDecisionMaker(app.AIDecisionMaker)`
- `app.AIBlackBoardController get_AIBlackBoardController()`
- `System.Void set_AIBlackBoardController(app.AIBlackBoardController)`
- `app.AISituationAgent get_AISituationAgent()`
- `System.Void set_AISituationAgent(app.AISituationAgent)`
- `app.WwiseContainerApp get_WwiseContainer()`
- `System.Void set_WwiseContainer(app.WwiseContainerApp)`
- `app.CharacterCommonActionSelector get_CommonActionSelector()`
- `System.Void set_CommonActionSelector(app.CharacterCommonActionSelector)`
- `app.HumanActionSelector get_HumanActionSelector()`
- `app.LocomotionController get_LocomotionCtrl()`
- `System.Void set_LocomotionCtrl(app.LocomotionController)`
- `app.ReactionToObstacleRequester get_ReactionToObstacleRequester()`
- `System.Void set_ReactionToObstacleRequester(app.ReactionToObstacleRequester)`
- `app.CharacterJointConstraintsLODProcessor get_JointConstraintsLOD()`
- `System.Void set_JointConstraintsLOD(app.CharacterJointConstraintsLODProcessor)`
- `System.Single get_MotionUpdateIntervalFrameByLODProcessor()`
- `System.Void set_MotionUpdateIntervalFrameByLODProcessor(System.Single)`
- `app.CharacterMeshVisibleToggler get_MeshVisibleToggler()`
- `System.Void set_MeshVisibleToggler(app.CharacterMeshVisibleToggler)`
- `app.Accessor_CharacterMotionVariables get_MotionVariables()`

## `app.EnemyManager` (managed=True, parent=`app.AppSingleton`1<app.EnemyManager>`)
### Key Fields
- `static System.Int32 _MAX_EXIST_ENEMY offset_base=0x10 offset_ptr=0x0`
- `System.Collections.Generic.List`1<app.Ch200000> _EnemyList offset_base=0x28 offset_ptr=0x18`
- `System.Collections.Generic.Dictionary`2<app.CharacterID,System.Collections.Generic.List`1<app.Ch200000>> _EnemyTable offset_base=0x30 offset_ptr=0x20`
- `via.threading.SimpleReaderWriterLock _EnemyListReadWriteLock offset_base=0x38 offset_ptr=0x28`
- `System.Collections.Generic.List`1<app.EnemyManager.StatusChangeConditionTypeInfo> StatusChangeConditionTypeList offset_base=0x40 offset_ptr=0x30`
- `System.Collections.Generic.List`1<app.EnemyManager.StatusChangeActionTypeInfo> StatusChangeActionTypeList offset_base=0x48 offset_ptr=0x38`
- `app.EnemyDeadCountManager _DeadCountManager offset_base=0x60 offset_ptr=0x50`
- `app.EnemyWaypointGenerator _WaypointGenerator offset_base=0x70 offset_ptr=0x60`
- `app.EnemyManager.GameSaveData.Ch251Data _Ch251Data offset_base=0x80 offset_ptr=0x70`
- `System.Collections.Generic.List`1<System.Int32> _Ch251UsableHeadNo offset_base=0x88 offset_ptr=0x78`
- `System.Collections.Generic.List`1<System.Int32> _Ch251UsingHeadNo offset_base=0x90 offset_ptr=0x80`
- `System.Collections.Generic.List`1<via.GameObject> _Ch225002TargetingList offset_base=0xa0 offset_ptr=0x90`
- `via.threading.SimpleReaderWriterLock _Ch225002TargetingListMutex offset_base=0xb0 offset_ptr=0xa0`
- `app.EnemyHardModeParameter _EnemyHardModeParam offset_base=0xe0 offset_ptr=0xd0`
- `System.Collections.Generic.List`1<app.EnemyManager.GameSaveData.Ch251002StealItem> _Ch251002StealItemList offset_base=0xf8 offset_ptr=0xe8`
- `app.MutexObject _Ch251002StealItemList_Mutex offset_base=0x100 offset_ptr=0xf0`
- `System.Collections.Generic.List`1<app.Character> RequestList offset_base=0x110 offset_ptr=0x100`
- `System.Collections.Generic.List`1<app.EnemyManager.BattleGroupInfo> _GroupBattleInfoList offset_base=0x118 offset_ptr=0x108`
- `System.Collections.Generic.Dictionary`2<app.GeneratorID,app.EnemyManager.BattleGroupInfo> _GroupBattleInfoListIDDict offset_base=0x120 offset_ptr=0x110`
- `System.Collections.Generic.List`1<app.EnemyManager.BattleMessageRegistData> _BattleMessageRegistDataList offset_base=0x128 offset_ptr=0x118`
- `static System.Int32 EatShareMaxCount offset_base=0x1c offset_ptr=0xc`
- `System.Collections.Generic.List`1<app.EnemyManager.ExclusiveOccupationInfo> OccupationInfos offset_base=0x138 offset_ptr=0x128`
### Key Methods
- `app.EnemyDeadCountManager get_DeadCountManager()`
- `app.EnemyWaypointGenerator get_WaypointGenerator()`
- `app.EnemyHardModeParameter get_EnemyHardModeParam()`
- `System.Void setup(app.EnemyManager.Parameter)`
- `System.Void addWaypointData(app.EnemyWaypointGenerator.EnemyWaypointGeneratorUserData)`
- `System.Void registerEnemy(app.Ch200000)`
- `System.Void removeEnemy(app.Ch200000)`
- `System.Boolean existEnemy(app.CharacterID)`
- `System.Void createLargeObstacle(via.Position, via.Quaternion, via.vec3, System.Single)`
- `System.Int32 selectCh251HeadNo(System.Collections.Generic.List`1<System.Int32>, System.Boolean)`
- `System.Boolean tryAddCh225002TargetingList(via.GameObject)`
- `System.Void removeCh225002TargetingList(via.GameObject)`
- `System.Boolean existsCh225002TargetingList(via.GameObject)`
- `System.Void initCh225002TargetingList()`
- `System.Void createStatusChangeTypeList()`
- `System.Void registBattleMessage(app.EnemyManager.BattleMessageRegistData)`
- `app.EnemyManager.BattleGroupInfo getBattleGroupInfo(app.GeneratorID)`
- `app.EnemyManager.BattleGroupInfo getBattleGroupInfo(app.Character)`
- `System.Void progBattleMessageGroupCaution(app.EnemyManager.BattleMessageRegistData)`
- `System.Void progClearHateTarget(app.EnemyManager.BattleMessageRegistData)`
- `System.Boolean registExclusiveOccupation(app.Character, via.GameObject, app.EnemyManager.OccupationTypeEnum)`
- `System.Boolean existOccupation(via.GameObject, app.EnemyManager.OccupationTypeEnum)`
- `System.Boolean checkOccupation(app.Character, via.GameObject, app.EnemyManager.OccupationTypeEnum)`
- `System.Void releaseExclusiveOccupation(app.Character, via.GameObject, app.EnemyManager.OccupationTypeEnum)`
- `System.Boolean isExclusive(app.EnemyManager.OccupationTypeEnum, via.GameObject)`

## `app.TalkManager` (managed=True, parent=`app.AppSingleton`1<app.TalkManager>`)
### Key Fields
- `System.Action`2<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData> OnStartPawnTalk offset_base=0x18 offset_ptr=0x8`
- `System.Action`3<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,System.Boolean> OnEndPawnTalk offset_base=0x20 offset_ptr=0x10`
- `System.Action`5<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,app.Character,System.Int32,app.AITarget> OnStartPawnTalkMonologue offset_base=0x28 offset_ptr=0x18`
- `System.Action`5<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,app.Character,System.Int32,System.Boolean> OnEndPawnTalkMonologue offset_base=0x30 offset_ptr=0x20`
- `app.DictionaryCatalog`2<System.UInt32,app.PawnTalkMonologueData> _PawnCommonTalkMonologueCatalog offset_base=0x38 offset_ptr=0x28`
- `app.DictionaryCatalog`2<app.QuestDefine.ID,app.PawnTalkMonologueData> _PawnQuestTalkMonologueCatalog offset_base=0x40 offset_ptr=0x30`
- `System.Collections.Concurrent.ConcurrentDictionary`2<app.TalkDefine.TalkTiming,System.Collections.Concurrent.ConcurrentDictionary`2<System.Int32,System.Collections.Generic.List`1<app.PawnTalkMonologueCategoryData>>> _PawnTalkMonologueDatabase offset_base=0x48 offset_ptr=0x38`
- `System.Collections.Concurrent.ConcurrentDictionary`2<System.UInt32,app.PawnTalkMonologueCategoryData> _PawnTalkRubDatabase offset_base=0x50 offset_ptr=0x40`
- `app.MutexObject _PawnTalkDatabaseLock offset_base=0x58 offset_ptr=0x48`
- `app.PLPartyTalkController.CategoryEvaluateResult[] _CategoryEvaluateResultList offset_base=0x68 offset_ptr=0x58`
- `app.NpcTalkMediator <NpcTalkMediator>k__BackingField offset_base=0x78 offset_ptr=0x68`
- `app.NpcTalkCatalog _NpcTalkCatalog offset_base=0x80 offset_ptr=0x70`
### Key Methods
- `System.Void add_OnStartPawnTalk(System.Action`2<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData>)`
- `System.Void remove_OnStartPawnTalk(System.Action`2<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData>)`
- `System.Void add_OnEndPawnTalk(System.Action`3<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,System.Boolean>)`
- `System.Void remove_OnEndPawnTalk(System.Action`3<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,System.Boolean>)`
- `System.Void add_OnStartPawnTalkMonologue(System.Action`5<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,app.Character,System.Int32,app.AITarget>)`
- `System.Void remove_OnStartPawnTalkMonologue(System.Action`5<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,app.Character,System.Int32,app.AITarget>)`
- `System.Void add_OnEndPawnTalkMonologue(System.Action`5<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,app.Character,System.Int32,System.Boolean>)`
- `System.Void remove_OnEndPawnTalkMonologue(System.Action`5<app.PawnTalkMonologueCategoryData,app.PawnTalkMonologueSegmentData,app.Character,System.Int32,System.Boolean>)`
- `System.Void onAwake(app.NpcTalkEnvironmentAtmosphereUserData)`
- `System.Void onStart()`
- `System.Void onAwakePawn()`
- `System.Void onStartPawn()`
- `System.Void onDestroyPawn()`
- `System.Void onUpdatePawn()`
- `System.Void onClearPawn()`
- `System.Void registerPawnMonologueDataCatalog(app.PawnTalkResourceCatalog.Item[])`
- `System.Void unregisterPawnMonologueDataCatalog(app.PawnTalkResourceCatalog.Item[])`
- `System.Void registerQuestPawnTalkDataToDatabase(app.QuestDefine.ID)`
- `System.Void unregisterQuestPawnTalkDataToDatabase(app.QuestDefine.ID)`
- `System.Void registerQuestPawnTalkResidentDataToDatabase(app.QuestDefine.ID, app.PawnTalkMonologueCategoryData)`
- `System.Void initializePawnCategoryEvaluation()`
- `app.PLPartyTalkController.CategoryEvaluateResult getPawnCategoryEvaluateResult(System.UInt32)`
- `app.PawnTalkMonologueCategoryData getPawnCategory(app.TalkDefine.TalkTiming, System.UInt32)`
- `app.PawnTalkMonologueCategoryData getPawnCategoryBored(app.TalkDefine.TalkTiming, System.UInt32)`
- `app.PawnTalkMonologueCategoryData getResponseCategoryByName(System.String)`
- `app.PawnTalkMonologueCategoryData getResponseCategoryByHash(System.UInt32)`
- `System.Collections.Generic.List`1<app.PawnTalkMonologueCategoryData> getPawnCategories(app.TalkDefine.TalkTiming, System.Boolean)`
- `System.Collections.Generic.List`1<app.PawnTalkMonologueCategoryData> getPawnBoredCategories(app.TalkDefine.TalkTiming, System.Boolean)`
- `System.Void notifyOnStartPawnTalk(app.PawnTalkMonologueCategoryData, app.PawnTalkMonologueSegmentData)`
- `System.Void notifyOnStartPawnTalkMonologue(app.PawnTalkMonologueCategoryData, app.PawnTalkMonologueSegmentData, app.Character, System.Int32, app.AITarget)`
- `System.Void notifyOnEndPawnTalk(app.PawnTalkMonologueCategoryData, app.PawnTalkMonologueSegmentData, System.Boolean)`
- `System.Void notifyOnEndPawnTalkMonologue(app.PawnTalkMonologueCategoryData, app.PawnTalkMonologueSegmentData, app.Character, System.Int32, System.Boolean)`
- `System.Void registerPawnTalkContents0014ResourceCatalog(app.PawnTalkContents0014ResourceCatalog.Item[])`
- `System.Void unregisterPawnTalkContents0014ResourceCatalog(app.PawnTalkContents0014ResourceCatalog.Item[])`
- `System.Boolean VoiceResourceLoadAndIsActive(System.Int32)`
- `app.NpcTalkCatalog get_NpcTalkCatalog()`

## `app.SoundVoiceManager` (managed=True, parent=`app.AppSingleton`1<app.SoundVoiceManager>`)
### Key Fields
- `System.Int32 PawnNum offset_base=0x1e0 offset_ptr=0x1d0`
- `static System.String PAWN_QUEST_DIALOG_HEADER_STR offset_base=0x10 offset_ptr=0x0`
- `static System.String CHARACTER_QUEST_DIALOG_HEADER_STR offset_base=0x18 offset_ptr=0x8`
- `static System.UInt32 DIALOG_SPECIFIC_CHARACTER_PARAM_INDEX offset_base=0x48 offset_ptr=0x38`
- `static System.UInt32 DIALOG_QUEST_DIALOGUE_PAWN_PARAM_INDEX offset_base=0x4c offset_ptr=0x3c`
- `static System.Collections.Generic.Dictionary`2<app.CharacterID,app.CharacterData.VoiceDefine> UNIQUE_VOICE_COMMON_MSG_CHARACTER_DICT offset_base=0x20 offset_ptr=0x10`
- `app.SoundVoiceManager.PlayerVoiceCatalogManager _PlayerVoice offset_base=0x10 offset_ptr=0x0`
- `app.SoundVoiceManager.PlayerVoiceCatalogManager _PlayerVoice_Contents0014 offset_base=0x18 offset_ptr=0x8`
- `app.SoundVoiceManager.PawnVoiceCatalogManager _PawnVoice offset_base=0x20 offset_ptr=0x10`
- `app.SoundVoiceManager.NpcVoiceCatalogManager _NpcVoice offset_base=0x28 offset_ptr=0x18`
- `app.SoundVoiceManager.CharacterVoiceCatalogManager _CharacterVoice offset_base=0x30 offset_ptr=0x20`
- `app.SoundVoiceManager.CharacterVoiceVariationCatalogManager _CharacterVoiceVariation offset_base=0x38 offset_ptr=0x28`
- `app.SoundVoiceManager.CharacterVoiceVariationCatalogManager_Contents0014 _CharacterVoiceVariation_Contents0014 offset_base=0x40 offset_ptr=0x30`
- `app.SoundVoiceManager.PawnTalkVoiceCatalogManager _PawnTalkVoice offset_base=0x48 offset_ptr=0x38`
- `app.SoundVoiceManager.PawnVoiceCatalogManager _PawnVoice_Contents0014 offset_base=0x50 offset_ptr=0x40`
- `app.SoundVoiceManager.PawnTalkVoiceCatalogManager _PawnTalk_Contents0014 offset_base=0x58 offset_ptr=0x48`
- `app.SoundVoiceManager.NpcTalkVoiceCatalogManager _NpcCmnTalkVoice offset_base=0x60 offset_ptr=0x50`
- `app.SoundVoiceManager.EventCatalogWeatherManager _EventBgmSe offset_base=0x68 offset_ptr=0x58`
- `app.SoundVoiceManager.EventCatalogManager _EventDialogVoice offset_base=0x70 offset_ptr=0x60`
- `app.SoundVoiceManager.EventPlayerVoiceCatalogManager _EventPlayerVoice offset_base=0x78 offset_ptr=0x68`
- `app.SoundVoiceManager.EventPawnVoiceCatalogManager _EventPawnVoice offset_base=0x80 offset_ptr=0x70`
- `app.SoundVoiceManager.EventMovieCatalogManager _EventMovie offset_base=0x88 offset_ptr=0x78`
- `app.SoundVoiceManager.CharacterSeCatalogManager _CharacterSe offset_base=0x90 offset_ptr=0x80`
- `System.Collections.Generic.Dictionary`2<app.QuestDefine.ID,app.WwiseContainerApp> _PawnQuestVoiceContainerDict offset_base=0x98 offset_ptr=0x88`
### Key Methods
- `System.Void registerPlayerVoiceCatalog(app.Gender, app.SoundVoiceManager.PlayerVoiceType, app.SoundVoiceManager.VoiceToneType, via.Prefab)`
- `System.Void unregisterPlayerVoiceCatalog(app.Gender, app.SoundVoiceManager.PlayerVoiceType, app.SoundVoiceManager.VoiceToneType)`
- `System.Boolean requestCreatePlayerVoice(app.Gender, app.SoundVoiceManager.PlayerVoiceType, app.SoundVoiceManager.VoiceToneType, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyPlayerVoice(System.Int32)`
- `System.Void registerPlayerVoiceCatalog_Contents0014(app.Gender, app.SoundVoiceManager.PlayerVoiceType, app.SoundVoiceManager.VoiceToneType, via.Prefab)`
- `System.Void unregisterPlayerVoiceCatalog_Contents0014(app.Gender, app.SoundVoiceManager.PlayerVoiceType, app.SoundVoiceManager.VoiceToneType)`
- `System.Boolean requestCreatePlayerVoice_Contents0014(app.Gender, app.SoundVoiceManager.PlayerVoiceType, app.SoundVoiceManager.VoiceToneType, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyPlayerVoice_Contents0014(System.Int32)`
- `System.Void registerPawnVoiceCatalog(app.Gender, app.SoundVoiceManager.PawnPersonalityType, app.SoundVoiceManager.VoiceToneType, via.Prefab)`
- `System.Void unregisterPawnVoiceCatalog(app.Gender, app.SoundVoiceManager.PawnPersonalityType, app.SoundVoiceManager.VoiceToneType)`
- `System.Boolean requestCreatePawnVoice(app.Gender, app.SoundVoiceManager.PawnPersonalityType, app.SoundVoiceManager.VoiceToneType, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyPawnVoice(System.Int32)`
- `System.Void registerNpcVoiceCatalog(app.CharacterData.VoiceDefine, app.SoundVoiceManager.VoiceToneType, via.Prefab)`
- `System.Void unregisterNpcVoiceCatalog(app.CharacterData.VoiceDefine, app.SoundVoiceManager.VoiceToneType)`
- `System.Boolean requestCreateNpcVoice(app.CharacterData.VoiceDefine, app.SoundVoiceManager.VoiceToneType, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyNpcVoice(System.Int32)`
- `System.Void registerCharacterVoiceCatalog(app.CharacterID, via.Prefab)`
- `System.Void unregisterCharacterVoiceCatalog(app.CharacterID)`
- `System.Boolean requestCreateCharacterVoice(app.CharacterID, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyCharacterVoice(System.Int32)`
- `System.Void registerCharacterVoiceVariationCatalog(app.CharacterID, System.Collections.Generic.List`1<via.Prefab>)`
- `System.Void unregisterCharacterVoiceVariationCatalog(app.CharacterID, System.Collections.Generic.List`1<via.Prefab>)`
- `System.Boolean requestCreateCharacterVoiceVariation(app.CharacterID, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyCharacterVariationVoice(System.Int32)`
- `System.Void registerCharacterVoiceVariationCatalog_Contents0014(app.CharacterID, app.Gender, System.Collections.Generic.List`1<via.Prefab>)`
- `System.Void unregisterCharacterVoiceVariationCatalog_Contents0014(app.CharacterID, app.Gender, System.Collections.Generic.List`1<via.Prefab>)`
- `System.Boolean requestCreateCharacterVoiceVariation_Contents0014(app.CharacterID, app.Gender, via.GameObject, System.Int32, System.Action`1<app.SoundVoiceManager.VoiceInstantiateResults>)`
- `System.Void requestDestroyCharacterVariationVoice_Contents0014(System.Int32)`
- `System.Void registerPawnTalkVoiceCatalog(app.Gender, app.SoundVoiceManager.PawnPersonalityType, app.SoundVoiceManager.VoiceToneType, via.Prefab)`
- `System.Void unregisterPawnTalkVoiceCatalog(app.Gender, app.SoundVoiceManager.PawnPersonalityType, app.SoundVoiceManager.VoiceToneType)`
- `System.Void registerNpcCmnTalkVoiceCatalog(app.CharacterData.VoiceDefine, app.SoundVoiceManager.VoiceToneType, via.Prefab)`
- `System.Void unregisterNpcCmnTalkVoiceCatalog(app.CharacterData.VoiceDefine, app.SoundVoiceManager.VoiceToneType)`
- `System.Void registerEventBgmSeCatalog(System.Int32, System.Int32, System.Boolean, via.Prefab)`
- `System.Void unregisterEventBgmSeCatalog(System.Int32, System.Int32, System.Boolean)`
- `System.Boolean requestCreateEventBgmSe(System.Int32, System.Int32, System.Boolean, via.GameObject, System.Int32, System.Action`1<app.SoundDictionaryCatalogManagerBase`1.ObjectInstantiateResults<System.ValueTuple`3<System.Int32,System.Int32,System.Boolean>>>)`
- `System.Void requestDestroyEventBgmSe(System.Int32)`

## `app.SoundManagerApp` (managed=True, parent=`app.AppSingleton`1<app.SoundManagerApp>`)
### Key Fields
- `app.WwiseContainerApp <ResidentContainer>k__BackingField offset_base=0x10 offset_ptr=0x0`
- `app.WwiseContainerApp <GeneralContainer>k__BackingField offset_base=0x18 offset_ptr=0x8`
- `app.WwiseContainerApp <ResidentContainer_Contents0014>k__BackingField offset_base=0x20 offset_ptr=0x10`
- `app.WwiseContainerApp <UIContainer_Contents0014>k__BackingField offset_base=0x28 offset_ptr=0x18`
- `app.WwiseHumanRequestReferenceTableContainer <HumanRequestReferenceTableContainer>k__BackingField offset_base=0x38 offset_ptr=0x28`
- `app.SoundDefine.WwiseMixerType <CurrentMixerType>k__BackingField offset_base=0x128 offset_ptr=0x118`
- `static System.Single <VolumeVoice>k__BackingField offset_base=0x30 offset_ptr=0x20`
- `static System.Single <VolumeVoiceHuman>k__BackingField offset_base=0x34 offset_ptr=0x24`
- `static System.Single <VolumeVoicePawn>k__BackingField offset_base=0x38 offset_ptr=0x28`
- `static System.Single <VolumeVoiceEnemy>k__BackingField offset_base=0x3c offset_ptr=0x2c`
- `static System.Boolean <EnablePadTrigger>k__BackingField offset_base=0x58 offset_ptr=0x48`
- `System.UInt32 _PlaySilentRequestId offset_base=0x12c offset_ptr=0x11c`
- `System.Boolean _IsPlayingSilentSource offset_base=0x14a offset_ptr=0x13a`
- `via.GameObject _PadSpeakerObject offset_base=0x48 offset_ptr=0x38`
- `System.Single _PlayerInsideRTPC offset_base=0x10c offset_ptr=0xfc`
- `System.Single _PlayerPosYRTPC offset_base=0x110 offset_ptr=0x100`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.WwiseOnOffTriggerAndStateRequestParam> PauseReqDict offset_base=0x50 offset_ptr=0x40`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.WwiseTriggerAndStateRequestParam> GameFlowReqDict offset_base=0x58 offset_ptr=0x48`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.WwiseTriggerAndStateRequestParam> MixerReqDict offset_base=0x68 offset_ptr=0x58`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.WwiseStateRequestParam> TitleSceneTypeReqDict offset_base=0x70 offset_ptr=0x60`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.WwiseOnOffTriggerAndStateRequestParam> FacilityReqDict offset_base=0x78 offset_ptr=0x68`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.WwiseStateRequestParam> TalkMixingCameraTypeReqDict offset_base=0x80 offset_ptr=0x70`
- `app.WwiseStateOnOffRequestParam[] OnOffStateReqParamList offset_base=0x88 offset_ptr=0x78`
- `app.SoundDefine.WwiseMixerType EventToPlayableMixerType offset_base=0x130 offset_ptr=0x120`
### Key Methods
- `app.WwiseContainerApp get_ResidentContainer()`
- `System.Void set_ResidentContainer(app.WwiseContainerApp)`
- `app.WwiseContainerApp get_GeneralContainer()`
- `System.Void set_GeneralContainer(app.WwiseContainerApp)`
- `app.WwiseContainerApp get_ResidentContainer_Contents0014()`
- `System.Void set_ResidentContainer_Contents0014(app.WwiseContainerApp)`
- `app.WwiseContainerApp get_UIContainer_Contents0014()`
- `System.Void set_UIContainer_Contents0014(app.WwiseContainerApp)`
- `app.WwiseHumanRequestReferenceTableContainer get_HumanRequestReferenceTableContainer()`
- `System.Void set_HumanRequestReferenceTableContainer(app.WwiseHumanRequestReferenceTableContainer)`
- `System.Single get_PlayerInsideRTPC()`
- `System.Void set_PlayerInsideRTPC(System.Single)`
- `System.Single get_PlayerPosYRTPC()`
- `System.Void set_PlayerPosYRTPC(System.Single)`
- `app.SoundDefine.WwiseMixerType get_CurrentMixerType()`
- `System.Void set_CurrentMixerType(app.SoundDefine.WwiseMixerType)`
- `static System.Single get_VolumeVoice()`
- `static System.Void set_VolumeVoice(System.Single)`
- `static System.Single get_VolumeVoiceHuman()`
- `static System.Void set_VolumeVoiceHuman(System.Single)`
- `static System.Single get_VolumeVoicePawn()`
- `static System.Void set_VolumeVoicePawn(System.Single)`
- `static System.Single get_VolumeVoiceEnemy()`
- `static System.Void set_VolumeVoiceEnemy(System.Single)`
- `static System.Boolean get_EnablePadTrigger()`
- `static System.Void set_EnablePadTrigger(System.Boolean)`
- `static System.Void setStateList(System.Collections.Generic.List`1<app.WwiseStateInfo>)`
- `System.Void triggerPad(app.WwiseContainerApp, System.UInt32)`
- `System.Int32 getSilentSourcePlayPosition()`
- `System.Void playEvent()`
- `System.Void stopEvent()`
- `System.Void setTalkMixingCameraTypeState(app.SoundDefine.WwiseTalkMixingCameraType)`
- `System.Void setCharaEditState(app.SoundDefine.WwiseCharaEditType, System.Boolean)`
- `System.Void setPossessionState(System.Boolean)`
- `System.Boolean setMixerState(app.SoundDefine.WwiseMixerType)`
- `System.Void setFacilityState(app.SoundDefine.WwiseFacilityType, System.Boolean)`

## `app.SaveDataManager` (managed=True, parent=`app.AppSingleton`1<app.SaveDataManager>`)
### Key Fields
- `app.SaveDataManager.SystemSaveData SystemSaveDataValue offset_base=0x18 offset_ptr=0x8`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.ISystemSaveData> SystemSaveManagerDic offset_base=0x20 offset_ptr=0x10`
- `app.SaveDataManager.GameSaveKeyData GameSaveKeyDataValue offset_base=0x28 offset_ptr=0x18`
- `app.SaveDataManager.GameSaveData GameSaveDataValue offset_base=0x30 offset_ptr=0x20`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.IGameSaveData> GameSaveManagerDic offset_base=0x38 offset_ptr=0x28`
- `System.Collections.Generic.List`1<app.IGameSaveData> GameSaveManagerList offset_base=0x40 offset_ptr=0x30`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.IGameSaveDataTarget> GameSaveTargetManagerDic offset_base=0x48 offset_ptr=0x38`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.IEditDemoGameSaveData> EditDemoGameSaveManagerDic offset_base=0x50 offset_ptr=0x40`
- `app.IGameSaveSlotDetailData RefGameSaveSlotDetailData offset_base=0x58 offset_ptr=0x48`
- `app.MutexObject GameSaveLockObj offset_base=0x60 offset_ptr=0x50`
- `System.Collections.Generic.Queue`1<app.SaveDataManager.Request> RequestQueue offset_base=0x68 offset_ptr=0x58`
- `app.SaveDataManager.Request CurrentRequest offset_base=0x70 offset_ptr=0x60`
- `app.SaveDataManager.Process CurrentProcess offset_base=0x90 offset_ptr=0x80`
- `System.Boolean UseGameSaveKey offset_base=0x94 offset_ptr=0x84`
- `System.Func`1<System.Boolean> ExecutableSaveLoadProcessEvent offset_base=0x88 offset_ptr=0x78`
### Key Methods
- `System.Void add_ExecutableSaveLoadProcessEvent(System.Func`1<System.Boolean>)`
- `System.Void remove_ExecutableSaveLoadProcessEvent(System.Func`1<System.Boolean>)`
- `System.Void registerSystemSaveData(app.ISystemSaveData)`
- `System.Void registerGameSaveData(app.IGameSaveData)`
- `System.Void registerGameSaveDataTarget(app.IGameSaveDataTarget)`
- `System.Void registerEditDemoGameSaveData(app.IEditDemoGameSaveData)`
- `System.Void registerGameSaveSlotDetailData(app.IGameSaveSlotDetailData)`
- `System.Void requestSaveSystemData(app.SaveDataManager.SaveLoadRequestArgs)`
- `System.Void requestSaveAuto(app.SaveDataManager.SaveLoadRequestArgs, System.UInt32[])`
- `System.Void requestSaveManual(System.Int32, app.SaveDataManager.SaveLoadRequestArgs, System.UInt32[])`
- `System.Void requestSaveSlot(System.Int32, app.SaveDataManager.SaveLoadRequestArgs, System.UInt32[])`
- `System.Void requestLoadSystemData(app.SaveDataManager.SaveLoadRequestArgs)`
- `System.Void requestLoadAuto(app.SaveDataManager.SaveLoadRequestArgs)`
- `System.Void requestLoadManual(System.Int32, app.SaveDataManager.SaveLoadRequestArgs)`
- `System.Void requestLoadSlot(System.Int32, app.SaveDataManager.SaveLoadRequestArgs, System.UInt32[])`
- `System.Void requestSavedataInitalize(app.SaveDataManager.SaveLoadRequestArgs)`
- `System.Void onSavedataInitalizeDone()`
- `System.Int32 getLoadingGameSlotId()`
- `System.Void save()`
- `System.Void load()`
- `System.Void loadGame()`
- `System.Void saveSystemSaveData()`
- `System.Void loadSystemSaveData()`
- `System.Void saveGameSaveData()`
- `System.Void loadGameSaveData()`
- `System.Boolean isSystemSaveDataIndex(System.Int32)`
- `System.Void requestSave(System.Int32, app.SaveDataManager.SaveLoadRequestArgs, System.UInt32[])`
- `System.Void requestLoad(System.Int32, app.SaveDataManager.SaveLoadRequestArgs, System.UInt32[])`
- `System.Boolean isExecutableSaveLoadProcess()`
- `System.Collections.Generic.List`1<app.SaveDataManager.SaveFileDetailData> tempGetSaveFileDetailList(System.Int32, System.Int32)`
- `System.Boolean isExistSaveData(System.Int32)`

## `app.OnlinePawnCacheManager` (managed=False, parent=`System.Object`)
### Key Fields
- `app.RelationPawnCache RelationCache offset_base=0x10 offset_ptr=0x0`
- `app.CommonPawnCache CommonCache offset_base=0x18 offset_ptr=0x8`
- `app.PawnServerController ServerCtrl offset_base=0x20 offset_ptr=0x10`
- `System.Collections.Concurrent.ConcurrentQueue`1<app.CacheRequestParam> _RequestQueue offset_base=0x30 offset_ptr=0x20`
- `app.CacheRequestParam _CurrentRequest offset_base=0x38 offset_ptr=0x28`
- `System.Action`1<app.PawnLocalCacheBase> <OnCacheUpdateSuccessed>k__BackingField offset_base=0x58 offset_ptr=0x48`
### Key Methods
- `System.Boolean get_IsEnableAutoUpdatePawnCache()`
- `System.Action`1<app.PawnLocalCacheBase> get_OnCacheUpdateSuccessed()`
- `System.Void set_OnCacheUpdateSuccessed(System.Action`1<app.PawnLocalCacheBase>)`
- `System.Void initialize(app.PawnServerController)`
- `System.Void postCacheUpdateSuccessed(app.PawnLocalCacheBase)`
- `System.Void addRequestQueue(app.CacheRequestParam)`
- `System.Void execQueue(app.CacheRequestParam)`

## `app.NetworkManager` (managed=True, parent=`app.AppSingleton`1<app.NetworkManager>`)
### Key Fields
- `static System.Single ConnectingGuiMinDispSec offset_base=0x10 offset_ptr=0x0`
- `app.Timer ConnectingPleaseWaitGuiDispTimer offset_base=0x10 offset_ptr=0x0`
- `System.String <ServerEnvironment>k__BackingField offset_base=0x18 offset_ptr=0x8`
- `System.Collections.Generic.Dictionary`2<System.Type,app.NetworkModeController> <ModeControllerDic>k__BackingField offset_base=0x20 offset_ptr=0x10`
- `System.Guid <ServerUserId>k__BackingField offset_base=0x90 offset_ptr=0x80`
- `System.Guid <ServerSlotId>k__BackingField offset_base=0x80 offset_ptr=0x70`
- `System.String <ServerPawnId>k__BackingField offset_base=0x40 offset_ptr=0x30`
- `System.Action OnOnlinePlay offset_base=0x58 offset_ptr=0x48`
- `System.Action OnOfflinePlay offset_base=0x60 offset_ptr=0x50`
- `System.Int32 _FriendPawnSplitNum offset_base=0xac offset_ptr=0x9c`
- `System.Int32 _OfficialPawnSplitNum offset_base=0xb0 offset_ptr=0xa0`
### Key Methods
- `System.String get_ServerEnvironment()`
- `System.Void set_ServerEnvironment(System.String)`
- `System.Collections.Generic.Dictionary`2<System.Type,app.NetworkModeController> get_ModeControllerDic()`
- `System.Void set_ModeControllerDic(System.Collections.Generic.Dictionary`2<System.Type,app.NetworkModeController>)`
- `System.Guid get_ServerUserId()`
- `System.Void set_ServerUserId(System.Guid)`
- `System.Guid get_ServerSlotId()`
- `System.Void set_ServerSlotId(System.Guid)`
- `System.String get_ServerPawnId()`
- `System.Void set_ServerPawnId(System.String)`
- `System.Boolean get_OnlinePlay()`
- `app.OnlineState get_OnlineState()`
- `System.Boolean get_IsOnlineSystem()`
- `System.Boolean get_IsOfflineSystem()`
- `System.Boolean get_IsForceOfflineSystem()`
- `System.Boolean get_IsOfflineNotReturnSystem()`
- `app.network.NetworkError.ErrorCause get_OnlineStateErrorCauseNo()`
- `System.Void add_OnOnlinePlay(System.Action)`
- `System.Void remove_OnOnlinePlay(System.Action)`
- `System.Void add_OnOfflinePlay(System.Action)`
- `System.Void remove_OnOfflinePlay(System.Action)`
- `app.OnlineState get__CurrentOnlinePlay()`
- `System.Int32 get__TheoreticalOfficialPawnMaxPage()`
- `System.Boolean networkServerEnvironmentSetting(System.String)`
- `System.Void onOnlinePlayAction()`
- `System.Void onOfflinePlayAction()`
- `System.Void requestOnlinePlay(System.Action, System.Action`1<app.network.NetworkError.ErrorCause>, System.Boolean, System.Boolean)`
- `System.Void requestTempOfflinePlay(System.Action, System.Action`1<app.network.NetworkError.ErrorCause>, app.network.NetworkError.ErrorCause)`
- `System.Void requestForceOfflinePlay(System.Action, System.Action`1<app.network.NetworkError.ErrorCause>)`
- `System.Void requestOfflinePlay(System.Action, System.Action`1<app.network.NetworkError.ErrorCause>)`
- `app.network.ServerTime getServerTime()`
- `System.Void registerNetworkMode(app.NetworkModeController)`
- `System.Void unregisterNetworkMode(app.NetworkModeController)`
- `!!0 getNetworkModeController()`
- `app.PawnServerController getPawnServerModeController()`
- `System.Boolean existNewPawnServerVersion()`

## `app.ItemManager` (managed=True, parent=`app.AppSingleton`1<app.ItemManager>`)
### Key Fields
- `app.ItemParameters ItemParams offset_base=0x18 offset_ptr=0x8`
- `app.ExItemParameters ExItemParams offset_base=0x20 offset_ptr=0x10`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.ItemCommonParam> _ItemDataDict offset_base=0x28 offset_ptr=0x18`
- `via.threading.SimpleReaderWriterLock ItemDataLocker offset_base=0x30 offset_ptr=0x20`
- `System.Collections.Generic.List`1<via.Prefab> ItemDataPrefabs offset_base=0x38 offset_ptr=0x28`
- `System.Collections.Generic.List`1<via.GameObject> ItemDataObjects offset_base=0x40 offset_ptr=0x30`
- `System.Collections.Generic.IReadOnlyDictionary`2<app.WeaponID,app.WeaponAdditionalParameter> _WeaponAdditionalDataDict offset_base=0x60 offset_ptr=0x50`
- `app.WeaponAdditionalData WeaponAdditionalData offset_base=0x78 offset_ptr=0x68`
- `app.ArmorAdditionalData <ArmorAdditionalData>k__BackingField offset_base=0x80 offset_ptr=0x70`
- `System.Collections.Generic.IReadOnlyDictionary`2<app.EquipSpecial,app.JewelryAdditionalParameter> _JewelryAdditionalDataDict offset_base=0x88 offset_ptr=0x78`
- `app.JewelryAdditionalData <JewelryAdditionalData>k__BackingField offset_base=0x90 offset_ptr=0x80`
- `app.ItemManager.ItemAutoCombiner AutoCombiner offset_base=0xf0 offset_ptr=0xe0`
- `System.Int32 PrevAddStockDay offset_base=0x408 offset_ptr=0x3f8`
- `System.Collections.Generic.List`1<app.ItemManager.ItemShopStockData> ItemShopStockDataList offset_base=0xf8 offset_ptr=0xe8`
- `static System.Int32 ItemShopStockDataMax offset_base=0x10 offset_ptr=0x0`
- `System.Collections.Generic.Dictionary`2<System.Int32,System.UInt32> ItemShopTotalPayDict offset_base=0x100 offset_ptr=0xf0`
- `static System.Int32 ItemShopNumMax offset_base=0x14 offset_ptr=0x4`
- `app.ItemShopAdditionalData ItemShopAdditionalData offset_base=0x108 offset_ptr=0xf8`
- `System.Collections.Generic.List`1<app.ItemManager.JunkData> JunkDataList offset_base=0x110 offset_ptr=0x100`
- `app.FlagController <GetItemFlag>k__BackingField offset_base=0x120 offset_ptr=0x110`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.ItemDropParam> EnemyDefaultItemDropDataDict offset_base=0x128 offset_ptr=0x118`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.ItemDropParam> EnemyItemDropDataDict offset_base=0x130 offset_ptr=0x120`
- `System.Int32 _UsedEnemyItemDropIdsCount offset_base=0x400 offset_ptr=0x3f0`
- `System.Collections.Generic.Dictionary`2<System.UInt32,System.Collections.Generic.List`1<app.ExtendedItemDropData.TableData>> EnemyDefaultExItemDropDataDict offset_base=0x138 offset_ptr=0x128`
### Key Methods
- `via.Folder get_ItemFolder()`
- `System.Void setItemParameters(app.ItemParameters)`
- `app.ItemParameters getItemParameters()`
- `System.Void setExItemParameters(app.ExItemParameters)`
- `app.ExItemParameters getExItemParameters()`
- `System.Collections.Generic.IReadOnlyDictionary`2<System.Int32,app.ItemCommonParam> get_ItemDataDict()`
- `System.Collections.Generic.IReadOnlyDictionary`2<System.String,System.Int32> get_EquipDataDict()`
- `System.Collections.Generic.IReadOnlyDictionary`2<app.WeaponID,app.WeaponAdditionalParameter> get_WeaponAdditionalDataDict()`
- `app.DowsingParameter get_DowsingParam()`
- `app.Wp10_003_00Parameter get_Wp10_003_00Param()`
- `app.ArmorAdditionalData get_ArmorAdditionalData()`
- `System.Void set_ArmorAdditionalData(app.ArmorAdditionalData)`
- `System.Collections.Generic.IReadOnlyDictionary`2<app.EquipSpecial,app.JewelryAdditionalParameter> get_JewelryAdditionalDataDict()`
- `app.JewelryAdditionalData get_JewelryAdditionalData()`
- `System.Void set_JewelryAdditionalData(app.JewelryAdditionalData)`
- `app.WeaponSpecialEfficacyParameter[] get_WeaponSpecialEfficacyParamProp()`
- `app.ArmorSpecialEfficacyParameter[] get_ArmorSpecialEfficacyParamProp()`
- `app.EquipmentAbilityData get_EquipmentAbilityData()`
- `System.Int32 get_BuyCrystalCount_PortCrystal()`
- `System.Void foreachJunkDataList(System.Action`1<app.ItemManager.JunkData>)`
- `System.Boolean existsJunkDataList(System.Predicate`1<app.ItemManager.JunkData>)`
- `app.FlagController get_GetItemFlag()`
- `System.Void set_GetItemFlag(app.FlagController)`
- `System.Collections.Generic.List`1<System.Int32> getGetItemIdList()`
- `System.Boolean isHaveGotItem(System.Int32)`
- `app.ExtendedItemDropData.TableType get_ExItemDropTableType()`
- `System.Void set_ExItemDropTableType(app.ExtendedItemDropData.TableType)`
- `app.IdListController`1<System.Int32> get_UsedEnemyItemDropIds()`
- `System.Void set_UsedEnemyItemDropIds(app.IdListController`1<System.Int32>)`
- `app.ItemDropUpJewelryController get_ItemDropUpJewelry()`
- `System.Void set_ItemDropUpJewelry(app.ItemDropUpJewelryController)`
- `System.Int32 getMoveInventoryPriority(app.ItemCommonParam)`
- `System.Boolean checkAutoCombineEnableTiming(app.ItemIDEnum)`
- `System.Boolean isHaveAutoSellEnableItem()`
- `System.Boolean checkHaveAutoSellEnableItem()`
- `System.Void autoSellItem()`

## `app.QuestManager` (managed=True, parent=`app.AppSingleton`1<app.QuestManager>`)
### Key Fields
- `System.Action`1<app.QuestDefine.ID> onUpdateContextEvent offset_base=0x10 offset_ptr=0x0`
- `System.Action`3<app.QuestDefine.ID,System.UInt32,System.Int32> onUpdateProcessorEvent offset_base=0x18 offset_ptr=0x8`
- `System.Boolean <OldExclusiveQuest>k__BackingField offset_base=0x325 offset_ptr=0x315`
- `System.Boolean <IsAllExistQuestSceneFolder>k__BackingField offset_base=0x328 offset_ptr=0x318`
- `System.Boolean <UpdatedQuestContext>k__BackingField offset_base=0x32e offset_ptr=0x31e`
- `System.Action`1<app.quest.action.UniqueAction088.EventType> OnFinishedNrdBattle offset_base=0x20 offset_ptr=0x10`
- `System.Boolean IsRequestQu040060SoundCall offset_base=0x331 offset_ptr=0x321`
- `app.MutexObject <QuestRewardLockObject>k__BackingField offset_base=0x28 offset_ptr=0x18`
- `app.DictionaryCatalog`2<System.UInt32,app.QuestCatalogData> QuestCatalogDict offset_base=0x30 offset_ptr=0x20`
- `via.threading.SimpleReaderWriterLock QuestCatalogDictLocker offset_base=0x38 offset_ptr=0x28`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.QuestManager.QuestEntity> EntityDict offset_base=0x40 offset_ptr=0x30`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.QuestAfterStoryEntity> AfterStoryDict offset_base=0x48 offset_ptr=0x38`
- `System.Collections.Generic.Dictionary`2<System.Int32,app.QuestManager.QuestClearRecordData> QuestClearRecordDict offset_base=0x58 offset_ptr=0x48`
- `via.threading.SimpleReaderWriterLock QuestClearRecordDictLocker offset_base=0x60 offset_ptr=0x50`
- `System.Collections.Generic.List`1<app.QuestProcessor> DistributedQuestProcessors offset_base=0x68 offset_ptr=0x58`
- `via.threading.SimpleReaderWriterLock DistributedQuestProcessorLocker offset_base=0x70 offset_ptr=0x60`
- `System.Collections.Generic.List`1<app.QuestDefine.ID> AfterStoryUpdateRequestList offset_base=0x78 offset_ptr=0x68`
- `System.Collections.Generic.Dictionary`2<System.Int32,System.Collections.Generic.Dictionary`2<System.UInt32,app.QuestVariable>> VariableDict offset_base=0x80 offset_ptr=0x70`
- `System.Collections.Generic.Dictionary`2<app.CharacterID,System.Collections.Generic.List`1<app.QuestNpcOverrideEntiry>> NpcOverrideDict offset_base=0x90 offset_ptr=0x80`
- `System.Collections.Generic.Dictionary`2<app.CharacterID,app.QuestNpcOverrideEntiry> CurrentNpcOverrideDict offset_base=0x98 offset_ptr=0x88`
- `System.Collections.Generic.List`1<app.CharacterID> QuestOverrideCharacterIDList offset_base=0xb0 offset_ptr=0xa0`
- `System.Int32 CurrentQuestOverrideIndex offset_base=0x2e4 offset_ptr=0x2d4`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.QuestSceneCollector> SceneCollectorDict offset_base=0xb8 offset_ptr=0xa8`
- `System.Collections.Generic.Dictionary`2<System.UInt32,app.QuestRewardData> RewardDict offset_base=0xc0 offset_ptr=0xb0`
### Key Methods
- `System.Void add_onUpdateContextEvent(System.Action`1<app.QuestDefine.ID>)`
- `System.Void remove_onUpdateContextEvent(System.Action`1<app.QuestDefine.ID>)`
- `System.Void add_onUpdateProcessorEvent(System.Action`3<app.QuestDefine.ID,System.UInt32,System.Int32>)`
- `System.Void remove_onUpdateProcessorEvent(System.Action`3<app.QuestDefine.ID,System.UInt32,System.Int32>)`
- `System.Boolean get_IsExclusiveQuest()`
- `System.Boolean get_OldExclusiveQuest()`
- `System.Void set_OldExclusiveQuest(System.Boolean)`
- `System.Boolean get_RequestedRetryUA010()`
- `System.Boolean get_CompleteRetryUA010()`
- `System.Boolean get_RequestedRetireUA010()`
- `System.Boolean get_CompleteRetireUA010()`
- `System.Boolean get_IsAllExistQuestSceneFolder()`
- `System.Void set_IsAllExistQuestSceneFolder(System.Boolean)`
- `System.Boolean get_IsStartSetup()`
- `System.Boolean get_UpdatedQuestContext()`
- `System.Void set_UpdatedQuestContext(System.Boolean)`
- `app.AppraiseCycleDefine.VoidEventType get_IsRequestJumpNrdBattleArea()`
- `app.MutexObject get_QuestRewardLockObject()`
- `System.Void set_QuestRewardLockObject(app.MutexObject)`
- `app.QuestProgressData get_QuestProgressData()`
- `System.Void set_QuestProgressData(app.QuestProgressData)`
- `app.QuestSkipData get_QuestSkipData()`
- `System.Void set_QuestSkipData(app.QuestSkipData)`
- `System.Void clear()`
- `System.Void requestUnloadScene()`
- `System.Int32 getQuestResultNo(app.QuestDefine.ID)`
- `System.Int32 getQuestResultNoNotReadLock(app.QuestDefine.ID)`
- `System.Int32 getQuestActionResultNo(app.QuestDefine.ID, System.UInt32)`
- `app.QuestManager.QuestEntity getQuestEnity(app.QuestDefine.ID)`
- `System.Boolean checkQuestConditionEnd(app.QuestDefine.ID)`
- `System.Boolean getQuestEndTime(app.QuestDefine.ID, System.Int32, System.Int32, System.Int32)`
- `System.Collections.Generic.List`1<app.QuestDefine.ID> getActiveQuestIDList()`
- `System.Boolean checkActivated(app.QuestDefine.ID)`
- `System.Int32 getClearRecordCount(app.QuestDefine.ID)`
- `System.Void registerUpdateProcessor(app.QuestProcessor)`
- `System.Boolean unregisterUpdateProcessor(app.QuestProcessor)`

## `app.PartyTaskController` (managed=False, parent=`via.Behavior`)
### Key Fields
- `app.PartyTaskController.CarryObjectTask _CarryObjectTask offset_base=0x50 offset_ptr=0x0`
### Key Methods
- `System.Boolean isEnable()`
- `System.Void update() vidx=15`
- `System.Void onDestroy() vidx=7`
- `System.Void .ctor()`

## `app.PartyReviveAction` (managed=False, parent=`app.UseCharacterAction`)
### Key Fields
- `System.Boolean IsCheckDownOnRevive offset_base=0x30 offset_ptr=0x10`
- `app.Player Player offset_base=0x28 offset_ptr=0x8`
### Key Methods
- `System.Void start(via.behaviortree.ActionArg) vidx=8`
- `System.Void update(via.behaviortree.ActionArg) vidx=9`
- `System.Void end(via.behaviortree.ActionArg) vidx=6`
- `System.Boolean isNeedRequestStandUpAfterRevived()`
- `System.Void removeRidill()`
- `System.Void .ctor()`

## `app.FormationManager` (managed=True, parent=`app.AppSingleton`1<app.FormationManager>`)
### Key Fields
- `System.Collections.Generic.Dictionary`2<app.CharacterID,System.Collections.Generic.List`1<app.FormationManager.FormationBase>> FormationDict offset_base=0x10 offset_ptr=0x0`
- `System.Collections.Generic.List`1[[app.FormationManager.AssignInfo, System.Private.CoreLib, Version=1.0.0.0, Culture=neutral, PublicKeyToken=null]][] AssignRequestArray offset_base=0x18 offset_ptr=0x8`
- `System.Collections.Generic.List`1[[app.FormationManager.AssignInfo, System.Private.CoreLib, Version=1.0.0.0, Culture=neutral, PublicKeyToken=null]][] UnAssignRequestArray offset_base=0x20 offset_ptr=0x10`
- `System.Collections.Generic.List`1[[app.FormationManager.AssignInfo, System.Private.CoreLib, Version=1.0.0.0, Culture=neutral, PublicKeyToken=null]][] CreateRequestArray offset_base=0x38 offset_ptr=0x28`
- `System.Collections.Generic.List`1[[app.FormationManager.AssignInfo, System.Private.CoreLib, Version=1.0.0.0, Culture=neutral, PublicKeyToken=null]][] DestroyRequestArray offset_base=0x40 offset_ptr=0x30`
### Key Methods
- `System.Nullable`1<via.Position> getFormationPosition(app.FormationManager.FormationID, app.FormationManager.AssignInfo)`
- `System.Collections.Generic.List`1<app.CharacterID> getFormationMemberCharacterIDList(app.FormationManager.FormationID, app.CharacterID, System.Boolean)`

## `app.MessageManager` (managed=True, parent=`app.AppSingleton`1<app.MessageManager>`)
### Key Methods
- `!!0 requestMessageHandler(System.Guid, via.Language)`
- `System.Void requestPause(System.Boolean, app.PauseManager.PauseType)`
