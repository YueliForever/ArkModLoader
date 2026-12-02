#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "ark/core/signature_resolver.hpp"

namespace ark::bindings {

inline constexpr std::string_view kAndroidArm64BaselineBuildId = "74c3213a586506c8178cce7b5e21e6abe2cc01df";

/**
 * Verified clean-baseline Itanium C++ ABI RTTI identifiers & verified virtual slots.
 * Baseline binary: Android arm64-v8a Build-ID 74c3213a586506c8178cce7b5e21e6abe2cc01df
 *
 * Scope: Strictly legitimate modding seams (VFS resource overlays, custom charts,
 * practice assist, runtime visual anomaly hooks, HUD/Settings UI, localization).
 */
struct CoreTargetNames {
    // P0: Engine & VFS
    static constexpr std::string_view kAppDelegate       = "AppDelegate";
    static constexpr std::string_view kCocosApplication  = "N7cocos2d11ApplicationE";
    static constexpr std::string_view kCocosDirector     = "N7cocos2d19DisplayLinkDirectorE";
    static constexpr std::string_view kCocosGLViewImpl   = "N7cocos2d10GLViewImplE";
    static constexpr std::string_view kCocosFileUtils    = "N7cocos2d9FileUtilsE";
    static constexpr std::string_view kFileUtilsAndroid  = "N7cocos2d16FileUtilsAndroidE";
    static constexpr std::string_view kMoFileReader          = "N9moFileLib21moFileReaderSingletonE";
    static constexpr std::string_view kBinLocalizationManager = "N10cocostudio22BinLocalizationManagerE";

    // P1: UI, Settings, Song Catalog & Audio
    static constexpr std::string_view kStartScene            = "StartScene";
    static constexpr std::string_view kMainMenuScene         = "MainMenuScene";
    static constexpr std::string_view kTopBar                = "TopBar";
    static constexpr std::string_view kSettingsLayerV2       = "SettingsLayerV2";
    static constexpr std::string_view kSongSelectScene       = "SongSelectScene";
    static constexpr std::string_view kSongListLayer         = "SongListLayer";
    static constexpr std::string_view kPackListLayer         = "PackListLayer";
    static constexpr std::string_view kSelectedSongLayer     = "SelectedSongLayer";
    static constexpr std::string_view kSongSelectionCell     = "SongSelectionCell";
    static constexpr std::string_view kPackSelectionCell     = "PackSelectionCell";
    static constexpr std::string_view kNormalGameResultScene = "NormalGameResultScene";
    static constexpr std::string_view kCourseGameResultScene = "CourseGameResultScene";
    static constexpr std::string_view kWorldGameResultScene  = "WorldGameResultScene";
    static constexpr std::string_view kHiddenSongIntroLayer  = "HiddenSongIntroLayer";
    static constexpr std::string_view kFinaleSongIntroLayer  = "FinaleSongIntroLayer";
    static constexpr std::string_view kPartnerSelectDialog   = "PartnerSelectDialog";
    static constexpr std::string_view kPartnerSelectListView = "PartnerSelectListView";
    static constexpr std::string_view kPartnerSelectExpanded = "PartnerSelectExpandedViewLayer";
    static constexpr std::string_view kBackgroundCharacter   = "BackgroundCharacter";
    static constexpr std::string_view kCharacter             = "Character";
    static constexpr std::string_view kCharacterAbility      = "CharacterAbility";
    static constexpr std::string_view kCutinEffectLayer      = "CutinEffectLayer";
    static constexpr std::string_view kStorySceneV2          = "StorySceneV2";
    static constexpr std::string_view kStoryLayerV2          = "StoryLayerV2";
    static constexpr std::string_view kStoryActSelectionLayer = "StoryActSelectionLayer";
    static constexpr std::string_view kStoryActOverviewLayer = "StoryActOverviewLayer";
    static constexpr std::string_view kStoryAct              = "StoryAct";
    static constexpr std::string_view kStoryEntry            = "StoryEntry";
    static constexpr std::string_view kStoryEntryNode        = "StoryEntryNode";
    static constexpr std::string_view kStoryPathV2           = "StoryPathV2";
    static constexpr std::string_view kStoryProgressNode     = "StoryProgressNode";
    static constexpr std::string_view kStoryTitleButton      = "StoryTitleButton";
    static constexpr std::string_view kStoryV2CharaDialog    = "StoryV2CharaDialog";
    static constexpr std::string_view kCharaV2StoryCell      = "CharaV2StoryCell";
    static constexpr std::string_view kVNScene               = "VNScene";
    static constexpr std::string_view kVNScript              = "VNScript";
    static constexpr std::string_view kChapterSelectScene    = "ChapterSelectScene";
    static constexpr std::string_view kMapSelectScene        = "MapSelectScene";
    static constexpr std::string_view kMapScene              = "MapScene";
    static constexpr std::string_view kCourseSelectScene     = "CourseSelectScene";
    static constexpr std::string_view kCourseCardNode        = "CourseCardNode";
    static constexpr std::string_view kCourseDetails         = "CourseDetails";
    static constexpr std::string_view kOngoingCourseState    = "OngoingCourseState";
    static constexpr std::string_view kParallelEventLayer    = "ParallelEventLayer";
    static constexpr std::string_view kParallelGameResultScene = "ParallelGameResultScene";
    static constexpr std::string_view kAudioManager          = "AudioManager";

    // P2: Core Gameplay MVC (Practice Assist, HUD, Chart & Visual Anomalies)
    static constexpr std::string_view kGameScene         = "GameScene";
    static constexpr std::string_view kGameModel         = "GameModel";
    static constexpr std::string_view kGameTimeline      = "GameTimeline";
    static constexpr std::string_view kScoreState        = "ScoreState";
    static constexpr std::string_view kLogicChart        = "LogicChart";
    static constexpr std::string_view kTrackLayer        = "TrackLayer";
    static constexpr std::string_view kTrackBase         = "TrackBase";
    static constexpr std::string_view kUILayer           = "UILayer";
    static constexpr std::string_view kPauseLayer        = "PauseLayer";
    static constexpr std::string_view kBackgroundLayer       = "BackgroundLayer";
    static constexpr std::string_view kBackgroundImage       = "BackgroundImage";
    static constexpr std::string_view kVisualControlHandler  = "GameSceneVisualControlHandler";
    static constexpr std::string_view kLogicCameraControl    = "LogicCameraControl";
    static constexpr std::string_view kLogicSceneControl     = "LogicSceneControl";
    static constexpr std::string_view kSpecialScenePrefix    = "SpecialScene";
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Verified AppDelegate vtable slot indices (matches Cocos2d-x 3.12 ApplicationProtocol).
 */
struct AppDelegateSlots {
    static constexpr size_t kApplicationDidFinishLaunching   = 2;  /* +0x10: verified ("Resources/") */
    static constexpr size_t kApplicationDidEnterBackground   = 3;  /* +0x18 */
    static constexpr size_t kApplicationWillEnterForeground  = 4;  /* +0x20: verified ("resyncSettingsOnReturningToApp") */
    static constexpr size_t kInitGLContextAttrs              = 6;  /* +0x30 */
    static constexpr size_t kExpectedSlotCount               = 13;
};

/**
 * Verified Cocos2d-x 3.12 FileUtils / FileUtilsAndroid virtual slots (53 total).
 * Verified via ARM64 disassembly in Phase 1.
 */
struct FileUtilsSlots {
    static constexpr size_t kPurgeCachedEntries        = 2;  /* +0x10 */
    static constexpr size_t kGetStringFromFile         = 5;  /* +0x28: calls slot[7] */
    static constexpr size_t kGetDataFromFile           = 6;  /* +0x30: calls slot[7] */
    static constexpr size_t kGetContents               = 7;  /* +0x38: calls slot[10], branches '/' -> POSIX */
    static constexpr size_t kGetFileData               = 8;  /* +0x40: calls slot[7] */
    static constexpr size_t kFullPathForFilename       = 10; /* +0x50: PRIMARY VFS HOOK (X8 indirect GameStdString) */
    static constexpr size_t kGetWritablePath           = 19; /* +0x98: Cocos2dxHelper::getCocos2dxWritablePath */
    static constexpr size_t kIsAbsolutePath            = 36; /* +0x120 */
    static constexpr size_t kInit                      = 44; /* +0x160: sets default "assets/" */
    static constexpr size_t kIsFileExistInternal       = 46; /* +0x170: SECONDARY VFS HOOK (checks '/' -> fopen) */
    static constexpr size_t kIsDirectoryExistInternal  = 47; /* +0x178: stat / AAssetManager_openDir */
    static constexpr size_t kExpectedSlotCount         = 53;
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

/**
 * Verified GameScene / PauseLayer / LogicChart / SpecialSceneModifier seams.
 */
struct GameplaySeams {
    static constexpr core::VerifiedEntry kJudgementBurst{"NoteBurstRenderer::emitJudgement"};
    static constexpr core::VerifiedEntry kSustainBurst{"NoteBurstRenderer::emitSustain"};
    static constexpr core::VerifiedEntry kPlayHitSfx{"AudioManager::playEffect"};
    static constexpr core::VerifiedEntry kRenderArcClip{"RenderArcNote::clipMesh"};
    static constexpr core::VerifiedEntry kArcSegmentSetStart{"ArcMeshSegment::setStart"};
    static constexpr core::VerifiedEntry kModelDelegateNoteMissedThunk{"GameModelDelegate::onNoteMissed thunk"};
    static constexpr core::VerifiedEntry kModelDelegateNoteJudgedThunk{"GameModelDelegate::onNoteJudged thunk"};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    static constexpr size_t kGameSceneExpectedSlots          = 169;
    static constexpr size_t kGameSceneOnEnterSlot            = 96;  /* +0x300: Node::onEnter (0xE2AEE8) */
    static constexpr size_t kGameSceneOnExitSlot             = 98;  /* +0x310: Node::onExit  (0x125C548) */
    static constexpr size_t kGameSceneVisitSlot              = 103; /* +0x338: Node::visit(Renderer*, Mat4&, u32, u32) (0xEC8FE4) */
    static constexpr size_t kGameSceneUpdateSlot             = 119; /* +0x3B8: Node::update(float dt) (0x10FD4B8) */
    static constexpr size_t kGameSceneInitSlot               = 155; /* +0x4D8: Node::init()  (0x771700) */
    static constexpr size_t kGameSceneSetPausedSlot          = 162; /* +0x510: setPaused(bool paused, bool showOverlay) */
    static constexpr size_t kGameSceneSpecialModSlot         = 163; /* +0x518: dynamic_cast on [this+0x308] */
    static constexpr size_t kGameSceneIsFinishedSlot         = 164; /* +0x520: ldrb w0, [this+0x49a] */
    static constexpr size_t kGameSceneQuitRequestedSlot      = 165; /* +0x528: quit confirmation dialog */
    static constexpr size_t kGameSceneNoteEventSlot          = 166; /* +0x530: TrackLayer / NoteBurst visual hook */
    static constexpr size_t kGameSceneNoteJudgedSlot         = 167; /* +0x538: onNoteJudged(LogicNote*, int judge, int earlyLate) */
    static constexpr size_t kGameSceneFinishSlot             = 168; /* +0x540: GameScene::finish(bool isEarlyOrLost) (0x93A018) */

    /* GameModelDelegate secondary vtable at 0x18C1A18 on the clean Android baseline. */
    static constexpr ptrdiff_t kGameModelDelegateOffset     = 0x2e8;
    static constexpr size_t kModelDelegateNoteMissedSlot    = 0;
    static constexpr size_t kModelDelegateNoteJudgedSlot    = 1;

    static constexpr size_t kPauseLayerExpectedSlots         = 198;
    static constexpr size_t kPauseLayerCreateOverlaySlot     = 197; /* +0x628: loads PauseOverlay.csb (0x181A0CC) */
    static constexpr size_t kPauseLayerOverlayRootOffset     = 752; /* +0x2F0: PauseOverlay CSB root Node* */

    /* Verified MainMenuScene member offsets (disassembled from 0x15ECD98) */
    static constexpr size_t kMainMenuCustomizeButtonOffset   = 0x368; /* ui::Button* ("img/1080/customize/themes-btn.png") */

    /* Verified GameScene member offsets (disassembled from 0xEC8FE4, 0x13C4E00, 0x93A018, 0x771700..0x772390, 0x1435B28) */
    static constexpr size_t kGameSceneVisualHandlerOffset    = 0x300; /* GameSceneVisualControlHandler* (0x77236c, 0xcea4f4) */
    static constexpr size_t kGameSceneSpecialModifierOffset  = 0x308; /* SpecialSceneModifier* */
    static constexpr size_t kGameSceneGameModeOffset         = 0x310; /* int32_t game mode (0x77173c, 0x771f04) */
    static constexpr size_t kGameSceneSongPtrOffset          = 0x318; /* Song* (0x771d68, 0x771eec) */
    static constexpr size_t kGameSceneDifficultyOffset       = 0x320; /* int32_t rating class (0x771d70, 0x771ef0) */
    static constexpr size_t kGameSceneGaugeTypeOffset        = 0x324; /* int32_t gauge type (0x771ef4) */
    static constexpr size_t kGameSceneCharacterAbilityOffset = 0x338; /* CharacterAbility* */
    static constexpr size_t kGameSceneFlag344Offset          = 0x344; /* uint8_t mirror/skill flag (0x771f08) */
    static constexpr size_t kGameSceneFlag348Offset          = 0x348; /* int32_t extra flag (0x771fc4) */
    static constexpr size_t kGameSceneInitialHpOffset        = 0x378; /* int32_t initial hp (0x771ee4, 0x771f20) */
    static constexpr size_t kGameSceneReplayCursorObjOffset  = 0x380; /* Timed visual action queue (0x1435b28) */
    static constexpr size_t kGameSceneTrackLayerOffset       = 0x3b0; /* TrackLayer* (Node*) */
    static constexpr size_t kGameSceneBackgroundLayerOffset  = 0x3b8; /* GameBackground* (Node*, [+0x2c8] = HPBar*) */
    static constexpr size_t kGameSceneUILayerOffset          = 0x3c0; /* UILayer* / HUD (Node*) */
    static constexpr size_t kUILayerSongOffset              = 0x328; /* Song*, UILayer init at 0x172e834 */
    static constexpr size_t kUILayerDifficultyOffset        = 0x330; /* int32_t rating class, 0x172e830 */
    static constexpr size_t kUILayerPauseButtonOffset       = 0x398; /* ui::Button*, UILayer::pause at 0x1314fb4 */
    static constexpr size_t kGameSceneGameModelOffset        = 0x3e0; /* Game* logic controller */
    static constexpr size_t kGameSceneLogicChartOffset       = 0x3e8; /* LogicChart* (0x771d98) */
    static constexpr size_t kGameSceneIsFinishedOffset       = 0x49a; /* uint8_t m_isFinished */
    static constexpr size_t kGameSceneNoFailOffset           = 0x34d;
    static constexpr size_t kArcSegmentStartPositionOffset  = 0x2f4;
    static constexpr size_t kGameSceneIsPausedOffset         = 0x4b0; /* uint8_t m_isPaused */
    static constexpr size_t kGameSceneFlag4B8Offset          = 0x4b8; /* uint8_t flag (0x771f10) */
    static constexpr size_t kGameSceneOverrideSpeedIntOffset = 0x4bc; /* int32_t highspeed*10 override (0x771d8c, 0x16a7ffc) */
    static constexpr size_t kGameSceneSizeBytes              = 0x4e0; /* sizeof(GameScene) (0x83fd5c, 0x1099608) */

    /* Verified GameSceneVisualControlHandler offsets (0x772308, 0x7e0484, 0x1145cd4) */
    static constexpr size_t kVisualHandlerGameModelOffset    = 0x2a0; /* GameModel* (0x7e04f4) */
    static constexpr size_t kVisualHandlerCameraCtrlOffset   = 0x2a8; /* CameraController* (0x1145d20, 0x1145e44) */
    static constexpr size_t kVisualHandlerTrackLayerOffset   = 0x2b8; /* TrackLayer* (0x772324) */
    static constexpr size_t kVisualHandlerLogicChartOffset   = 0x2c0; /* LogicChart* (0x7e04d8) */
    static constexpr size_t kVisualHandlerTrackAlphaOffset   = 0x2cc; /* int32_t track alpha [0..255] (0x772334, 0x7e056c) */

    /* Verified timed visual queue at [GameScene+0x380] (0x1435b68) */
    static constexpr size_t kReplayQueueVecBeginOffset       = 0x20;  /* 12-byte entries {int32_t time_ms, int32_t action, int32_t ...} */
    static constexpr size_t kReplayQueueVecEndOffset         = 0x28;
    static constexpr size_t kReplayQueueCursorOffset         = 0x38;  /* size_t next event index */
    static constexpr size_t kReplayQueueEntryStride          = 0x0c;

    /* Verified sub-object offsets */
    static constexpr size_t kBackgroundHpBarOffset           = 0x2c8; /* HPBar* inside GameBackground */
    static constexpr size_t kTrackLayerSizeBytes             = 0x3d0; /* sizeof(TrackLayer) (0x772094, 0x14d0108) */
    static constexpr size_t kTrackLayerCameraOffset          = 0x2f8; /* CameraController* inside TrackLayer (0x1718a64) */
    static constexpr size_t kTrackLayerFlag3C0Offset         = 0x3c0; /* uint8_t flag (0x1823a58, 0x132cf48) */
    static constexpr size_t kTrackLayerTail3C4Offset         = 0x3c4; /* uint64_t 0xffffffff00000000 sentinel (0x772128) */
    static constexpr size_t kGameCameraControllerOffset      = 0x20;  /* CameraController* inside GameModel (0x1571620) */
    static constexpr size_t kGameLogicChartOffset            = 0x28;  /* LogicChart* inside GameModel (0x12d8f80, 0x1571744) */
    static constexpr size_t kGameTimelineOffset              = 0x30;  /* GameTimeline* inside GameModel */
    static constexpr size_t kGameStateOffset                 = 0x38;  /* ScoreState* inside GameModel */
    static constexpr size_t kGameDelegateOffset              = 0x40;  /* GameModelDelegate* inside GameModel (0x79a2b8, 0xcea8cc) */
    static constexpr size_t kGameCurrentEffectiveBpmOffset   = 0x4c;  /* float active timing effective_bpm (0x1190054, 0x11900d8) */
    static constexpr size_t kGameCurrentRawBpmOffset         = 0x50;  /* float active timing raw_bpm (0x119004c, 0x11900d0) */
    static constexpr size_t kGameEnwidenCamStartMsOffset     = 0x54;  /* int32_t enwidencamera start_ms (0x7e0508, 0x1488858) */
    static constexpr size_t kGameEnwidenCamEnableOffset      = 0x58;  /* int32_t enwidencamera toggle 0/1 (0x7e0508, 0x1488878) */
    static constexpr size_t kGameEnwidenCamDurMsOffset       = 0x5c;  /* float enwidencamera duration_ms (0x7e0504, 0x148885c) */
    static constexpr size_t kGameEnwidenCamFactorOffset      = 0x60;  /* float camera widen [1.0..1.5] (0x14888d8) */
    static constexpr size_t kGameEnwidenCamPrevFactorOffset  = 0x64;  /* float previous frame widen (0x148886c) */
    static constexpr size_t kGameEnwidenLaneStartMsOffset    = 0x68;  /* int32_t enwidenlanes start_ms (0x7e0530, 0x14888d4) */
    static constexpr size_t kGameEnwidenLaneEnableOffset     = 0x6c;  /* int32_t enwidenlanes toggle 0/1 (0x7e0530, 0x14888ec) */
    static constexpr size_t kGameEnwidenLaneDurMsOffset      = 0x70;  /* float enwidenlanes duration_ms (0x7e052c, 0x14888dc) */
    static constexpr size_t kGameExtraLanesAlphaOffset       = 0x74;  /* float extra 6K lanes alpha [0..1] (0x1488920, 0xae00f0) */
    static constexpr size_t kGameFlag78Offset                = 0x78;  /* int32_t flag (0x14cff84) */
    static constexpr size_t kGameNotesVectorBeginOffset      = 0xa0;  /* LogicNote** begin inside GameModel (0x1571820) */
    static constexpr size_t kGameNotesVectorEndOffset        = 0xa8;  /* LogicNote** end inside GameModel (0x1571820) */
    static constexpr size_t kGameActiveTouchesBeginOffset    = 0x120; /* Active touch records begin (0x1488904) */
    static constexpr size_t kGameActiveTouchesEndOffset      = 0x128; /* Active touch records end */
    static constexpr size_t kGameActiveTouchStride           = 0x28;  /* 40-byte entry (0x1488928) */
    static constexpr size_t kGameActiveTouchAliveOffset      = 0x20;  /* uint8_t alive flag (0x1488968) */
    static constexpr size_t kGameIsPausedOffset              = 0x138; /* uint8_t inside GameModel */
    static constexpr size_t kGameFlag13DOffset               = 0x13d; /* uint8_t flag (0x14cff80) */

    /* Verified LogicChart & LogicTimingEvent offsets (0x146d44c, 0x12b85f0..0x12b8fa4, 0xec9e1c, 0x1167578, 0xcc7070) */
    static constexpr size_t kLogicChartAllNotesBeginOffset   = 0x20;  /* LogicNote** begin (0x132f43c, 0x146d54c) */
    static constexpr size_t kLogicChartAllNotesEndOffset     = 0x28;
    static constexpr size_t kLogicChartTimingVecsBeginOffset = 0x38;  /* std::vector<LogicTimingEvent*>** begin (0xec9e1c, 0xcc7078) */
    static constexpr size_t kLogicChartTimingVecsEndOffset   = 0x40;
    static constexpr size_t kLogicChartTimingGrpBeginOffset  = 0x50;  /* TimingGroupAttr** begin (0x132f424) */
    static constexpr size_t kLogicChartTimingGrpEndOffset    = 0x58;
    static constexpr size_t kTimingGroupHiddenFlagOffset     = 0x02;  /* uint8_t hidden inside TimingGroupAttr (0x132f44c) */
    static constexpr size_t kLogicChartArcGroupsBeginOffset  = 0x68;  /* LogicArcGroup** begin (0xdd313c, 0x146d4ec) */
    static constexpr size_t kLogicChartArcGroupsEndOffset    = 0x70;
    static constexpr size_t kLogicChartMaxNoteMsOffset       = 0xbc;  /* int32_t max note ms; build sets last timing end = +1,000,000 (0xecb084) */
    static constexpr size_t kLogicChartAudioOffsetOffset     = 0xc4;  /* int32_t AudioOffset (0x12b8f74) */
    static constexpr size_t kLogicChartTimingDensityOffset   = 0xc8;  /* float TimingPointDensityFactor (0x12b8fa4) */
    static constexpr size_t kLogicChartIsMirrorOffset        = 0xcd;  /* uint8_t mirror mode (0x12b8638, 0x14cff44) */
    static constexpr size_t kLogicChartCustomMirrorMapFlagOffset = 0xd4; /* uint8_t custom arc mirror table flag (0x11af688) */
    static constexpr size_t kLogicChartNoteSpeedOffset       = 0xf0;  /* float noteSpeed highspeed (0x12b863c, 0x14cff40) */
    static constexpr size_t kLogicChartScrollFactorOffset    = 0xf4;  /* float (noteSpeed * 180.0f) / bpm_base (0x12b8ee8) */
    static constexpr size_t kLogicChartSkyInputFlipOffset    = 0x110; /* uint8_t extended/April-Fools arc rules flag (0x13bd4f4, 0x1571748) */
    static constexpr size_t kLogicChartPreserveExtraArcColorOffset = 0x111; /* uint8_t keep arc color > 1 on mirror (0x11af668) */
    static constexpr size_t kLogicTimingEventStartMsOffset   = 0x10;  /* int32_t start_time_ms (0x11675cc, 0xcc70c4) */
    static constexpr size_t kLogicTimingEventEndMsOffset     = 0x14;  /* int32_t end_time_ms (0xec9e88, 0xcc70c4) */
    static constexpr size_t kLogicTimingEventEffBpmOffset    = 0x18;  /* float raw_bpm * scroll_factor (0x11675bc) */
    static constexpr size_t kLogicTimingEventBeatsOffset     = 0x1c;  /* float beats_per_bar (0x11675d0) */
    static constexpr size_t kLogicTimingEventRawBpmOffset    = 0x20;  /* float authored AFF bpm (0x11675d0) */
    static constexpr size_t kLogicTimingEventSecPerBeatOff   = 0x28;  /* float 60.0f / effective_bpm (0x11675d4, 0xcc709c) */

    /* Verified LogicNote & NotePosition offsets (disassembled from LogicNote::init 0xa8fde8,
       LogicTap::init 0x1661ce4, LogicTap::slot[4] 0x93b0cc, GameScene::onNoteJudged 0x1718a58,
       LogicArcNote::init 0xd596f4, touch_start 0x1571854..0x157196c) */
    static constexpr size_t kLogicNoteMissedFlagOffset       = 0x0c;  /* uint8_t missed/expired */
    static constexpr size_t kLogicNoteJudgedFlagOffset       = 0x0d;  /* uint8_t judged/hit */
    static constexpr size_t kLogicNoteJudgeResultOffset      = 0x10;  /* int32_t (-1 unjudged) */
    static constexpr size_t kLogicNoteTimingGroupOffset      = 0x14;  /* int32_t timing group id */
    static constexpr size_t kLogicNoteStartTimeMsOffset      = 0x18;  /* int32_t start timing_ms */
    static constexpr size_t kLogicNoteEndTimeMsOffset        = 0x1c;  /* int32_t end timing_ms (== start for Tap/ArcTap) */
    static constexpr size_t kLogicNoteStartPosOffset         = 0x20;  /* NotePosition* */
    static constexpr size_t kLogicNoteEndPosOffset           = 0x28;  /* NotePosition* */
    static constexpr size_t kLogicNoteRenderNoteOffset       = 0x40;  /* RenderNote* (cocos2d::Node subclass) */
    static constexpr size_t kLogicNoteTimingEventOffset      = 0x48;  /* LogicTimingEvent* */
    static constexpr size_t kLogicNoteTimingGroupIdxOffset   = 0x50;  /* int32_t timing group index (0x132f478) */
    static constexpr size_t kLogicNoteActiveFlagOffset       = 0x54;  /* uint8_t active/judgeable flag (0x1571858) */
    static constexpr size_t kLogicNoteGroupHiddenOffset      = 0x55;  /* uint8_t hidden by hidegroup (0x132f490) */
    static constexpr size_t kLogicNoteIdOffset               = 0x58;  /* int32_t sequential note id */

    /* Verified LogicLongNoteBase (LogicHoldNote / LogicArcNote) & LogicArcGroup offsets (0xf019d8, 0xcea818, 0xf0b400) */
    static constexpr size_t kLogicLongNoteHeldFlag0Offset    = 0x5c;  /* uint8_t isBeingHeld (0xf01aa4, 0xcea5c4) */
    static constexpr size_t kLogicLongNoteHeldFlag1Offset    = 0x5d;  /* uint8_t hold sub-state (0xf01aa4) */
    static constexpr size_t kLogicLongNoteTickedFlagOffset   = 0x5e;  /* uint8_t hasJudgedTick (0xcea854) */
    static constexpr size_t kLogicLongNoteJudgePtsBeginOff   = 0x70;  /* JudgePoint* begin (0xf01a08, 0xcea7d0) */
    static constexpr size_t kLogicLongNoteJudgePtsEndOff     = 0x78;  /* JudgePoint* end */
    static constexpr size_t kLogicLongNoteJudgePtStride      = 0x0c;  /* sizeof(JudgePoint) = 12 (0x1262470) */
    static constexpr size_t kLogicLongNoteJudgePtTimeOff     = 0x00;  /* int32_t timing_ms */
    static constexpr size_t kLogicLongNoteJudgePtJudgedOff   = 0x08;  /* uint8_t judged (0xcea81c, 0xcea840) */
    static constexpr size_t kLogicHoldTouchedFlagOffset      = 0xa0;  /* uint8_t hold touched/activated flag (0x1571c48, 0x11e6300) */

    /* Verified LogicNote / LogicLongNoteBase virtual slots */
    static constexpr size_t kLogicNoteExpectedSlots          = 10;
    static constexpr size_t kLogicLongNoteExpectedSlots      = 14;
    static constexpr size_t kLogicNoteUpdateSlot             = 3;     /* +0x18: update(int32_t timeMs, float floorPos) */
    static constexpr size_t kLogicLongNoteOnHeldSlot         = 12;    /* +0x60: LogicHoldNote::onHeld (0x00d0a30c) / LogicArcNote (0x008bc1f4) */

    static constexpr size_t kLogicArcGroupLockFlag0Offset    = 0x10;  /* uint8_t locked/touched (0xf0b420, 0xdd31f0) */
    static constexpr size_t kLogicArcGroupLockFlag1Offset    = 0x11;  /* uint8_t (0xdd31f0) */
    static constexpr size_t kLogicArcGroupLockFlag2Offset    = 0x12;  /* uint8_t (0xdd31f4) */
    static constexpr size_t kLogicArcGroupLockExpireMsOffset = 0x14;  /* int32_t lock expire ms, -1 = none (0xf0b424) */
    static constexpr size_t kLogicArcGroupTouchedFrameOffset = 0x22;  /* uint8_t touched this frame (0xf0b404) */
    static constexpr size_t kLogicArcGroupHoldingOffset      = 0x30;  /* uint8_t isHolding (0xf0b428) */
    static constexpr size_t kLogicArcGroupHighlightTimerOff  = 0x34;  /* int32_t highlight timer, -1 = none (0xf0b470) */
    static constexpr size_t kLogicArcGroupLastTouchMsOffset  = 0x38;  /* int32_t last touch ms (0xf0b434) */

    /* Verified LogicCameraControl & LogicSceneControl offsets (0x1340614, 0xd02bac, 0x7e0484, 0x1145d38) */
    static constexpr size_t kLogicCameraControlDurMsOffset   = 0x90;  /* int32_t duration_ms (0x1340728, 0x1145d38) */
    static constexpr size_t kLogicSceneControlTypeOffset     = 0x5c;  /* int32_t type (0..3 visual, 4 hidegroup, 5 enwidencamera, 6 enwidenlanes) */
    static constexpr size_t kLogicSceneControlParam1Offset   = 0x60;  /* float param1 (duration_ms for enwiden/fade) */
    static constexpr size_t kLogicSceneControlParam2Offset   = 0x64;  /* int32_t param2 (enable/hidden toggle) */

    static constexpr size_t kLogicArcVoidTypeOffset          = 0x9c;  /* int32_t 0=solid arc, >=1=skyline/void (0xd59768, 0xd59838) */
    static constexpr size_t kLogicArcColorStateOffset        = 0xa8;  /* ArcColorHandState* (6.x: 0xa8, 7.x: 0xb0; LogicArcNote::onHeld 0x8bc214 / 0x13c65c8) */
    static constexpr size_t kLogicArcArcTapsBeginOffset      = 0x118; /* LogicArcTapNote** begin (0x1571928) */
    static constexpr size_t kLogicArcArcTapsEndOffset        = 0x120; /* LogicArcTapNote** end (0x1571928) */
    static constexpr size_t kLogicArcColorOffset             = 0x154; /* int32_t 0=blue, 1=red, 2=green (0xd59818) */
    static constexpr size_t kLogicArcTapWorldPosOffset       = 0x78;  /* Vec3 touch center before parent offset (0x1571948) */
    static constexpr size_t kLogicArcStartYFactorOffset     = 0xa0;  /* float authored start y (0xECAD80 -> 0xD5976C), also used at 0xA7A964 */
    static constexpr size_t kLogicArcEndYFactorOffset       = 0xa4;  /* float authored end y (0xECAD80 -> 0xD5976C) */
    static constexpr size_t kLogicArcTouchPointOffset       = 0xcc;  /* Vec2 live center before parent offset (0xa7a9b0) */
    static constexpr size_t kLogicArcGroupPtrOffset          = 0xd8;  /* LogicArcGroup* shared across connected arcs (6.x: 0xd8, 7.x: 0xe0) */
    static constexpr size_t kArcColorStateRedTimerOffset     = 0x34;  /* int32_t red-arc tint timer, -1 = normal (0x17b2cf8, 0x1658050) */
    static constexpr size_t kArcColorStateRedStartOffset     = 0x38;  /* int32_t red-arc start time, -1 = normal (0x165800c, 0x1658050) */

    static constexpr size_t kRenderNoteJudgeXOffset          = 0x2a0; /* int32_t judge world X (slot[164] 0x7e53e0) */
    static constexpr size_t kRenderNoteJudgeYOffset          = 0x2a4; /* int32_t judge world Y (slot[165] 0x137de34) */
    static constexpr size_t kRenderNoteLogicNoteOffset       = 0x2a8; /* LogicNote* (slot[161] 0x017550e4) */
    static constexpr size_t kRenderArcBodyNodeOffset         = 0x2b8; /* cocos2d::Node* m_arcBody segments container (0x14247a0, 0x17a32f4) */
    static constexpr size_t kRenderArcHeadNodeOffset         = 0x2c0; /* cocos2d::Node* arc head container (0x17a32ec) */
    static constexpr size_t kRenderArcTapModelOffset         = 0x2c8; /* airborne model (ctor 0x1272a38) */
    static constexpr size_t kRenderArcCapSpriteOffset        = 0x2d0; /* cocos2d::Sprite* m_arcCap (arc_cap.png, detached child of TrackLayer, 0x17a32e4) */
    static constexpr size_t kRenderArcTapGroundShadowOffset = 0x2d0; /* ground quad (0x0902070..0x09021b0) */

    /* Verified RenderNote virtual slots across RenderTapNote/RenderHoldNote/RenderArcNote/RenderArcTapNote/RenderFlickNote */
    static constexpr size_t kRenderNoteExpectedSlots         = 168;
    static constexpr size_t kRenderNoteGetLogicNoteSlot      = 161;   /* +0x508: LogicNote* getLogicNote() (0x017550e4) */
    static constexpr size_t kRenderNoteUpdatePosSlot         = 162;   /* +0x510: void updatePosition() */
    static constexpr size_t kRenderNoteUpdateSlot            = 163;   /* +0x518: void update(int32_t timeMs), called from TrackLayer::visit->0x1801c80 */
    static constexpr size_t kRenderArcEnableClipSlot         = 166;   /* +0x530: void enableClip() sets clipMesh gate (6.x: 0x129020c, 7.x: 0x13639f4) */

    /* Verified authentic 3D world hitbox dimensions (disassembled from 0xadff94 & 0x8b9078..0x8b9310) */
    static constexpr float kWorldLaneWidth                   = 425.0f;
    static constexpr float kWorldTrackHalfWidth              = 850.0f;
    static constexpr float kWorldGroundTouchZMin             = -500.0f;
    static constexpr float kWorldGroundTouchZMax             = 500.0f;
    static constexpr float kWorldArcTapHalfWidth             = 302.0f; /* 90 + 212 */
    static constexpr float kWorldArcTapUpHeight              = 250.0f;
    static constexpr float kWorldArcTapDownHeight            = 310.0f; /* 250 + 60 */
    static constexpr float kWorldArcHalfWidth                = 190.0f; /* 90 + 100 */
    static constexpr float kWorldArcHalfHeight               = 250.0f;

    static constexpr size_t kNotePosXOffset                  = 0x0c;  /* float sky x (0 for ground notes) */
    static constexpr size_t kNotePosYOffset                  = 0x10;  /* float sky y (0 for ground notes) */
    static constexpr size_t kNotePosLaneOffset               = 0x14;  /* float ground lane [0..5], -100.0f for sky */

    static constexpr size_t kNotePosTouchLaneOffset          = 0x10;  /* int32_t native ground lane code 1..6 (0x1571890) */
    static constexpr size_t kNotePosSkyTouchOffset           = 0x14;  /* float horizontal fraction (0x157196c) */

    /* Verified JudgeType & EarlyLate enums (disassembled from UILayer::showJudge 0x7c5ee8..0x7c6180) */
    static constexpr int32_t kJudgeMaxPure                   = 0;     /* hit_pure.png (shiny pure) */
    static constexpr int32_t kJudgePure                      = 1;     /* hit_pure.png (early/late pure) */
    static constexpr int32_t kJudgeFar                       = 2;     /* hit_far.png */
    static constexpr int32_t kJudgeLost                      = 3;     /* hit_lost.png */
    static constexpr int32_t kEarlyLateNone                  = 0;     /* exact / none */
    static constexpr int32_t kEarlyLateEarly                 = 1;     /* "EARLY" */
    static constexpr int32_t kEarlyLateLate                  = 2;     /* "LATE" */

    /* Verified GameTimeline offsets (disassembled from Game::currentTimeMs 0x1756F70 & 0x165b380) */
    static constexpr size_t kTimelineStartMonoMsOffset       = 0x10;  /* low 32 bits of steady-clock reference */
    static constexpr size_t kTimelineOverrideMsOffset        = 0x20;  /* int32_t */
    static constexpr size_t kTimelinePausedTimeBaseOffset    = 0x24;  /* chart time minus raw audio (0x996b14) */
    static constexpr size_t kTimelineAudioOffsetMsOffset     = 0x28;  /* int32_t */
    static constexpr size_t kTimelineUseOverrideOffset       = 0x2d;  /* uint8_t */
    static constexpr size_t kTimelineAudioStartedOffset      = 0x2e;  /* uint8_t, set on native BGM start (0x165b434) */
    static constexpr size_t kTimelineRawAudioMsOffset        = 0x34;  /* int32_t */
    static constexpr size_t kTimelineAudioStartChartMsOffset = 0x38;  /* subtracted from chart time on native resume (0x996b48) */
    static constexpr size_t kTimelineMusicStartOffset        = 0x30;

    /* Verified TrackBase & BackgroundImage live texture offsets (0xcef00c & 0x1415768) */
    static constexpr size_t kTrackBaseSpriteOffset           = 0x300; /* cocos2d::Sprite* m_trackSprite */
    static constexpr size_t kBackgroundImageSpriteOffset     = 0x2e0; /* cocos2d::Sprite* m_bgSprite */

    /* Verified ScoreState offsets (disassembled from UILayer::update 0x13C4E00, ScoreState::init 0x107BC48, registerJudge 0xCA0B68) */
    static constexpr size_t kGameStateMaxComboOffset         = 0x10;  /* int32_t max combo (0xca0f3c) */
    static constexpr size_t kGameStateScoreOffset            = 0x14;  /* int32_t live score */
    static constexpr size_t kGameStateScoreShadowOffset      = 0x18;  /* int32_t score / 3 shadow (0xca0ee0) */
    static constexpr size_t kGameStateHpOffset               = 0x1c;  /* float HP / recollection rate [0..100] */
    static constexpr size_t kGameStateInitialHpOffset        = 0x54;  /* float initial gauge HP (0x107bd14) */
    static constexpr size_t kGameStateComboOffset            = 0x5c;  /* int32_t combo */
    static constexpr size_t kGameStateMaxPureOffset          = 0x60;  /* int32_t shiny pure */
    static constexpr size_t kGameStatePureOffset             = 0x64;  /* int32_t pure */
    static constexpr size_t kGameStateFarOffset              = 0x68;  /* int32_t far */
    static constexpr size_t kGameStateLostOffset             = 0x6c;  /* int32_t lost */
    static constexpr size_t kGameStateMaxPureShadowOffset    = 0x70;  /* int32_t max_pure / 6 shadow (0xca0f2c) */
    static constexpr size_t kGameStatePureShadowOffset       = 0x74;  /* int32_t pure / 5 shadow (0xca0f30) */
    static constexpr size_t kGameStateFarShadowOffset        = 0x78;  /* int32_t far * 2 shadow (0xca0f30) */
    static constexpr size_t kGameStateFarLateOffset          = 0x80;  /* int32_t far late count (0xca0dc8) */
    static constexpr size_t kGameStateFarEarlyOffset         = 0x84;  /* int32_t far early count (0xca0d98) */
    static constexpr size_t kGameStatePureLateOffset         = 0x88;  /* int32_t pure late count (0xca0dd8) */
    static constexpr size_t kGameStatePureEarlyOffset        = 0x8c;  /* int32_t pure early count (0xca0db8) */
    static constexpr size_t kGameStateFinalScorePtrOffset    = 0xb8;  /* Score* finalized on finish */
    static constexpr size_t kGameStatePartnerComboTrigOffset = 0xc0;  /* int32_t partner combo triggers (0xca0f7c) */
    static constexpr size_t kGameStateDeltaSumOffset         = 0xe8;  /* int32_t total timing delta sum (0xca0ea4) */
    static constexpr size_t kGameStateTimedCountOffset       = 0xec;  /* int32_t timed judgements count (0xca0ea4) */
    /* Arcaea 7.3.1+ LifeBarState indirection (0 on 6.x baseline -> inline HP at kGameStateHpOffset) */
    static constexpr size_t kGameStateLifeBarActiveIdxOffset = 0x00;  /* 7.3.1+: 0x9c int32_t active LifeBarState index */
    static constexpr size_t kGameStateLifeBarVecBeginOffset  = 0x00;  /* 7.3.1+: 0xa0 LifeBarState** begin */
    static constexpr size_t kGameStateLifeBarVecEndOffset    = 0x00;  /* 7.3.1+: 0xa8 LifeBarState** end */
    static constexpr size_t kLifeBarStateHpOffset            = 0x00;  /* 7.3.1+: 0x10 float hp inside LifeBarState */
    static constexpr size_t kLifeBarStateInitialHpOffset     = 0x00;  /* 7.3.1+: 0x48 float initial hp inside LifeBarState */

    static constexpr size_t kLogicChartParseAffSlot          = 2;   /* +0x10: "AudioOffset" / "TimingPointDensityFactor" */
    static constexpr size_t kSpecialSceneModifierBaseSlots   = 173; /* cocos2d::Node(161) + 12 anomaly hooks */
    static constexpr size_t kSpecialSceneAnomalyTickSlot     = 161; /* +0x508: update(GameScene*) */
    static constexpr size_t kSpecialSceneAnomalyTriggerSlot  = 162; /* +0x510: onFinish(GameScene*, bool) */
    static constexpr size_t kSpecialSceneAudioFadeSlot       = 163; /* +0x518: shouldFadeOutAudioOnFinish() */
    static constexpr size_t kSpecialSceneFinishDelaySlot     = 164; /* +0x520: getResultDelayOffset() */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
};

/**
 * Verified SongSelectScene & SongDatabase seams.
 * Disassembled from SongSelectScene vtable (0x18d0410, 193 slots):
 *  - slot[172] 0x08B788C : onDifficultyChanged(int32_t newDiff)
 *  - slot[188] 0x15A00E8 : songSelected(Song*, int32_t diff, int32_t mode, MapStep*, bool, bool)
 *  - slot[189] 0x124F1A4 : selectSong(Song*, int32_t diff, bool preview)
 *  - slot[190] 0x08E0B78 : verified [GameManager + 0x20] = SongDatabase*, 0x07A68A4 = getSongById
 */
struct SongSelectSeams {
    static constexpr core::VerifiedEntry kSongDbGetById{"SongDatabase::getSongById"};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    static constexpr size_t kSongSelectExpectedSlots       = 193;
    static constexpr size_t kSongSelectOnDiffChangedSlot   = 172; /* +0x560 (0x08B788C) */
    static constexpr size_t kSongSelectSongSelectedSlot    = 188; /* +0x5E0 (0x15A00E8) */
    static constexpr size_t kSongSelectSelectSongSlot      = 189; /* +0x5E8 (0x124F1A4) */

    static constexpr size_t kSelectedSongPtrOffset         = 0x408; /* Song* m_selectedSong */
    static constexpr size_t kSelectedDifficultyOffset      = 0x410; /* int32_t m_selectedDifficulty */
    static constexpr size_t kSongIdStringOffset            = 0x00;  /* GameStdString Song::id (0x124f220) */
    static constexpr size_t kGameManagerSongDbOffset       = 0x20;  /* SongDatabase* inside GameManager (0x8e0bc0) */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Verified Story Mode & Visual Novel seams (Build-ID 74c3213a).
 * Disassembled from:
 *  - StorySceneV2 (vtable 0x18dc880, 170 slots): slot[162] 0x012e34b8 copies [StoryEntry+0x08]
 *  - VNScene      (vtable 0x188d000, 163 slots): slot[162] 0x00b9a890 ("app-data/story/vn/", "layouts/vn/VNDialogBox.csb")
 *  - VNScript     (vtable 0x18d1380,   3 slots): slot[2]   0x00a52b8c loads script via FileUtils::getStringFromFile
 */
struct StorySeams {
    static constexpr size_t kStorySceneExpectedSlots    = 170;
    static constexpr size_t kStorySceneOpenEntrySlot    = 162; /* +0x510 (0x012e34b8) */
    static constexpr size_t kStoryEntryIdOffset         = 0x08; /* GameStdString entry id */

    static constexpr size_t kVNSceneExpectedSlots       = 163;
    static constexpr size_t kVNSceneInitWithScriptSlot  = 162; /* +0x510 (0x00b9a890) */
    static constexpr size_t kVNSceneScriptPtrOffset     = 0x360; /* VNScript* */
    static constexpr size_t kVNSceneEntryPtrOffset      = 0x3c8; /* StoryEntry* */

    static constexpr size_t kVNScriptExpectedSlots      = 3;
    static constexpr size_t kVNScriptLoadSlot           = 2;   /* +0x10 (0x00a52b8c) */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

/**
 * Verified Offline Sandbox / Online Isolation Signatures (Build-ID 74c3213a).
 * Strictly used to PREVENT custom songs, practice assist, and custom challenge sessions
 * from uploading scores or syncing modded records to official online servers.
 */
struct OnlineIsolationSignatures {
    static constexpr core::VerifiedEntry kOnlineEligible{"ScorePolicy::online_eligible"};
    static constexpr core::VerifiedEntry kCloudScores{"ScorePolicy::cloud_scores"};
    static constexpr core::VerifiedEntry kCloudClears{"ScorePolicy::cloud_clears"};
    static constexpr core::VerifiedEntry kReloadScoreRows{"ScorePolicy::reload_score_rows"};
    static constexpr core::VerifiedEntry kRebuildScoreObjects{"ScorePolicy::rebuild_score_objects"};
    static constexpr core::VerifiedEntry kNormalSubmit{"ScorePolicy::normal_submit"};
    static constexpr core::VerifiedEntry kNormalOffline{"ScorePolicy::normal_offline"};

    /* Additional ResultScene online-submit -> offline-completion pairs (Build-ID 74c3213a):
       all 7 share identical [scene+0x2E8]->[+0x18] ResultData* and offline(scene, false) ABI. */
    static constexpr core::VerifiedEntry kParallelSubmit{"ScorePolicy::parallel_submit"};
    static constexpr core::VerifiedEntry kParallelOffline{"ScorePolicy::parallel_offline"};
    static constexpr core::VerifiedEntry kBeyondSubmit{"ScorePolicy::beyond_submit"};
    static constexpr core::VerifiedEntry kBeyondOffline{"ScorePolicy::beyond_offline"};
    static constexpr core::VerifiedEntry kWorldSubmit{"ScorePolicy::world_submit"};
    static constexpr core::VerifiedEntry kWorldOffline{"ScorePolicy::world_offline"};
    static constexpr core::VerifiedEntry kBreachedSubmit{"ScorePolicy::breached_submit"};
    static constexpr core::VerifiedEntry kBreachedOffline{"ScorePolicy::breached_offline"};
    static constexpr core::VerifiedEntry kParallelLinkPlaySubmit{"ScorePolicy::parallel_linkplay_submit"};
    static constexpr core::VerifiedEntry kParallelLinkPlayOffline{"ScorePolicy::parallel_linkplay_offline"};
    static constexpr core::VerifiedEntry kLinkPlaySubmit{"ScorePolicy::linkplay_submit"};
    static constexpr core::VerifiedEntry kLinkPlayOffline{"ScorePolicy::linkplay_offline"};

    static constexpr std::array<core::VerifiedEntry, 7> kResultSubmits = {
        kNormalSubmit, kParallelSubmit, kBeyondSubmit, kWorldSubmit,
        kBreachedSubmit, kParallelLinkPlaySubmit, kLinkPlaySubmit
    };
    static constexpr std::array<core::VerifiedEntry, 7> kResultOfflines = {
        kNormalOffline, kParallelOffline, kBeyondOffline, kWorldOffline,
        kBreachedOffline, kParallelLinkPlayOffline, kLinkPlayOffline
    };

    /* All 5 native result-panel builders reading ResultData+172 (notsaved_back / notsaved_text + 0x1337E1C save gate). */
    static constexpr core::VerifiedEntry kResultBuilderNormal{"ResultPanel::build_normal"};
    static constexpr core::VerifiedEntry kResultBuilderAlt1{"ResultPanel::build_alt1"};
    static constexpr core::VerifiedEntry kResultBuilderAlt2{"ResultPanel::build_alt2"};
    static constexpr core::VerifiedEntry kResultBuilderAlt3{"ResultPanel::build_alt3"};
    static constexpr core::VerifiedEntry kResultBuilderAlt4{"ResultPanel::build_alt4"};

    static constexpr std::array<core::VerifiedEntry, 5> kResultBuilders = {
        kResultBuilderNormal, kResultBuilderAlt1, kResultBuilderAlt2,
        kResultBuilderAlt3, kResultBuilderAlt4
    };

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    /* Verified GameManager / ScoreManager / ResultData ABI offsets (Build-ID 74c3213a) */
    static constexpr uintptr_t kGameManagerSingletonRva        = 0x19EB9A8; /* GOT 0x198B700 -> GameManager* */
    static constexpr size_t    kGameManagerScoreManagerOffset  = 0x30;      /* ScoreManager* (+48) */
    static constexpr size_t    kScoreManagerDbOffset           = 0x00;      /* sqlite3* (+0, verified 0x0F5C5A4) */
    static constexpr size_t    kScoreManagerScoresVecOffset    = 0x108;     /* std::vector<ResultData*> (+264, 0x106F630) */
    static constexpr size_t    kScoreManagerClearsVecOffset    = 0x120;     /* std::vector<ClearEntry> (+288, 0x0FDB1B4) */
    static constexpr size_t    kScoreManagerShadowSize         = 336;       /* sizeof(ScoreManager) */
    static constexpr size_t    kResultSceneHolderOffset        = 0x2E8;     /* ResultHolder* (+744, 0x1489FE0) */
    static constexpr size_t    kResultHolderDataOffset         = 0x18;      /* ResultData* (+24, 0x1489FE8) */
    static constexpr size_t    kResultDataSongIdOffset         = 0x38;      /* GameStdString song_id (+56, 0x148A004) */
    static constexpr size_t    kResultDataNotSavedOffset       = 0xAC;      /* uint8_t not_saved (+172, 0x1337E18) */

    /* All 9 verified result-upload online_eligible() return RVAs across all 8 GameResultScene
       classes: Normal (0x1337EB0, 0x1338244), Parallel (0x0E97EC4), Beyond (0x17FD3A0),
       World (0x184CE74), Breached (0x109B0AC), Course (0x0B14C80),
       ParallelLinkPlay (0x0FA02A4), LinkPlay (0x1660FFC). */
    static constexpr std::array<uintptr_t, 9> kResultUploadCheckReturnRvas = {
        0x1337EB0, 0x1338244, 0x0E97EC4, 0x17FD3A0, 0x184CE74, 0x109B0AC,
        0x0B14C80, 0x0FA02A4, 0x1660FFC
    };
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
};

/**
 * Verified 6-Stage Note / AFF Pipeline Signatures (Build-ID 74c3213a).
 * Prologues verified against the clean libcocos2dcpp.so. The entries document
 * native seams independently of whether a host installs an adapter.
 */
struct NotePipelineSignatures {
    static constexpr core::VerifiedEntry kParseNoteDispatch{"NotePipeline::parse_note_dispatch"};
    static constexpr core::VerifiedEntry kLogicFactory{"NotePipeline::logic_factory"};
    static constexpr core::VerifiedEntry kRenderFactory{"NotePipeline::render_factory"};
    /* TrackLayer::visit at 0x1273160 passes TrackLayer* and its vector at +0x2C8 in x1.
       0xFE368C reads the vector through x1, and 0xFE36F8 reads a LogicNote's RenderNote. */
    static constexpr core::VerifiedEntry kTrackRenderPrepare{"TrackLayer::prepare_render"};
    static constexpr core::VerifiedEntry kTouchStart{"NotePipeline::touch_start"};
    /* Direct-call native scoring routines invoked from Tap scoring (0x79A198) & Hold/Arc tick eval (0xCEA488). */
    static constexpr core::VerifiedEntry kScoreStateRegisterJudge{"ScoreState::registerJudge"};
    static constexpr core::VerifiedEntry kScoreStateRegisterMiss{"ScoreState::registerMiss"};
};

/**
 * Verified Native Chart Compilation Pipeline Signatures (Build-ID 74c3213a).
 * All 16-byte prologues verified directly against clean libcocos2dcpp.so.
 */
struct ChartCompilationSignatures {
    static constexpr core::VerifiedEntry kParseAst{"ChartCompile::parse_ast"};
    static constexpr core::VerifiedEntry kAffParse{"ChartCompile::aff_parse"};
    static constexpr core::VerifiedEntry kAstDestroy{"ChartCompile::ast_destroy"};
    static constexpr core::VerifiedEntry kChartDestroy{"ChartCompile::chart_destroy"};
    static constexpr core::VerifiedEntry kParseStatement{"ChartCompile::parse_statement"};
    static constexpr core::VerifiedEntry kParseNote{"ChartCompile::parse_note"};
    static constexpr core::VerifiedEntry kParseGroup{"ChartCompile::parse_group"};
    static constexpr core::VerifiedEntry kStringSplit{"ChartCompile::string_split"};
    static constexpr core::VerifiedEntry kLogicFactory{"ChartCompile::logic_factory"};
    static constexpr core::VerifiedEntry kRenderFactory{"ChartCompile::render_factory"};
    static constexpr core::VerifiedEntry kRenderArcTapCtor{"ChartCompile::render_arctap_ctor"};
    static constexpr core::VerifiedEntry kAuthoredArcTapGate{"ChartCompile::authored_arctap_gate"};
    static constexpr core::VerifiedEntry kSceneControlGate{"ChartCompile::scenecontrol_gate"};
    static constexpr core::VerifiedEntry kCameraControlGate{"ChartCompile::camera_control_gate"};
    static constexpr core::VerifiedEntry kGetOrCreateArcGroup{"ChartCompile::get_or_create_arc_group"};
    static constexpr core::VerifiedEntry kArcMeshInit{"ChartCompile::arc_mesh_init"};
    static constexpr core::VerifiedEntry kArcMaterial{"ChartCompile::arc_material"};
    static constexpr core::VerifiedEntry kArcTapPosition{"ChartCompile::arctap_position"};
    static constexpr core::VerifiedEntry kTokenReadInt{"ChartCompile::token_read_int"};
    static constexpr core::VerifiedEntry kTokenReadFloat{"ChartCompile::token_read_float"};
    static constexpr core::VerifiedEntry kTokenReadIdent{"ChartCompile::token_read_ident"};
    static constexpr core::VerifiedEntry kTokenExpect{"ChartCompile::token_expect"};
    static constexpr core::VerifiedEntry kTimingEventCtor{"ChartCompile::timing_event_ctor"};
    static constexpr core::VerifiedEntry kTimingEventInit{"ChartCompile::timing_event_init"};
    static constexpr core::VerifiedEntry kTimingVecPush{"ChartCompile::timing_vec_push"};
    static constexpr core::VerifiedEntry kRefAutorelease{"ChartCompile::ref_autorelease"};
    static constexpr core::VerifiedEntry kNotePosResolve{"ChartCompile::note_pos_resolve"};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    /* Token stream global & static token descriptor RVAs (Build-ID 74c3213a) */
    static constexpr uintptr_t kTokenGlobalRva             = 0x19DEB00;
    static constexpr uintptr_t kDescriptorLParenRva        = 0x19D8620;
    static constexpr uintptr_t kDescriptorRParenRva        = 0x19D1038;
    static constexpr uintptr_t kDescriptorCommaRva         = 0x19D8A08;
    static constexpr uintptr_t kDescriptorSemicolonRva     = 0x19D0BF8;
    static constexpr uintptr_t kTimingEventVtableRva       = 0x18B9B58;

    /* Verified RenderNote / RenderArcTapNote / LogicNote offsets */
    static constexpr size_t kLogicNoteProgressZOffset      = 0x30; /* int32_t Z progress (+48) */
    static constexpr size_t kRenderArcMeshChildOffset      = 0x2B8; /* Node* arc mesh container (+696) */
    static constexpr size_t kRenderArcTapMayaHiddenOffset  = 0x2D9; /* uint8_t Maya lower-hidden (+729) */
    static constexpr size_t kAstNotesVecOffset             = 0x18; /* std::vector<AstNote*> (+24) */
    static constexpr size_t kAstTimingGroupsVecOffset      = 0x30; /* std::vector<AstGroup*> (+48) */
    static constexpr size_t kLogicChartSongIdPtrOffset     = 0x10; /* GameStdString* (+16) */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
};

/**
 * Verified Advanced Input Pipeline, Gesture & Continuous Hitbox Signatures (Build-ID 74c3213a).
 * All 16-byte prologues verified directly against clean libcocos2dcpp.so.
 */
struct AdvancedInputSignatures {
    static constexpr core::VerifiedEntry kArcTapJudgeCallSite{"AdvancedInput::arctap_judge_call_site"};
    static constexpr core::VerifiedEntry kTouchStart{"InputPipeline::touch_start"};
    static constexpr core::VerifiedEntry kTouchMoveActive{"InputPipeline::touch_move_active"};
    static constexpr core::VerifiedEntry kContinuousUpdate{"InputPipeline::continuous_update"};
    static constexpr core::VerifiedEntry kArcTapHitCheck{"InputPipeline::arctap_hit_check"};
    static constexpr core::VerifiedEntry kTapSettle{"InputPipeline::tap_settle"};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    /* Verified GameModel & Touch record offsets (Build-ID 74c3213a; Touch::getLocationInView 0x170536C: ldur d0, [x0, #0x1c]) */
    static constexpr size_t kGameModelInputBypassOffset    = 0x139; /* uint8_t (+313) native input bypass */
    static constexpr size_t kActiveTouchRecordTouchPtrOff  = 0x18;  /* cocos2d::Touch* (+24 in 40B record) */
    static constexpr size_t kCocosTouchIdOffset            = 0x0C;  /* int32_t touch id (+12) */
    static constexpr size_t kCocosTouchPointXOffset        = 0x1C;  /* float current _point.x (+28, top-down UI points) */
    static constexpr size_t kCocosTouchPointYOffset        = 0x20;  /* float current _point.y (+32, top-down UI points) */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
};

/**
 * Verified Rich Graphics, Dynamic GLSL Shaders, Post-Processing, Video & Presentation
 * Direct-Call Signatures (Build-ID 74c3213a).
 * Zero inline code patching required: works identically on ARM64 devices and x86_64 Houdini.
 */
struct GraphicsMediaSignatures {
    static constexpr core::VerifiedEntry kGLProgramCreate{"Gfx::shader_create"};
    static constexpr core::VerifiedEntry kShaderRegister{"Gfx::shader_register"};
    static constexpr core::VerifiedEntry kShaderCacheInstance{"Gfx::shader_cache_instance"};
    static constexpr core::VerifiedEntry kShaderCacheFind{"Gfx::shader_cache_find"};
    static constexpr core::VerifiedEntry kNodeShaderState{"Gfx::node_shader_state"};
    static constexpr core::VerifiedEntry kShaderSetFloat{"Gfx::shader_set_float"};
    static constexpr core::VerifiedEntry kShaderSetVec2{"Gfx::shader_set_vec2"};
    static constexpr core::VerifiedEntry kShaderSetVec4{"Gfx::shader_set_vec4"};
    static constexpr core::VerifiedEntry kShaderSetTexture{"Gfx::shader_set_texture"};
    static constexpr core::VerifiedEntry kShaderRefresh{"Gfx::shader_refresh"};
    static constexpr core::VerifiedEntry kTextureCacheGet{"Gfx::texture_cache_get"};
    static constexpr core::VerifiedEntry kTextureCacheLoad{"Gfx::texture_cache_load"};
    static constexpr core::VerifiedEntry kScreenFxHostCreate{"Gfx::screen_fx_host_create"};
    static constexpr core::VerifiedEntry kVideoFactory{"Gfx::video_factory"};
    static constexpr core::VerifiedEntry kTrackDisplayHide{"Gfx::track_display_hide"};
    static constexpr core::VerifiedEntry kTrackDisplayShow{"Gfx::track_display_show"};
    static constexpr core::VerifiedEntry kTrackInfoMask{"Gfx::track_info_mask"};
    static constexpr core::VerifiedEntry kUiGroupOpacity{"Gfx::ui_group_opacity"};
    static constexpr core::VerifiedEntry kGameplayEffectRoot{"Gfx::gameplay_effect_root"};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    /* Verified Cocos2d-x 3.12 Sprite & GameScene graphics offsets */
    static constexpr size_t kNodeSetGLProgramSlot          = 93;    /* +0x2E8 */
    static constexpr size_t kSpriteQuadOffset              = 0x3DC; /* V3F_C4B_T2F_Quad (4 * 24B = 96B) */
    static constexpr size_t kGameSceneScreenFxHostOffset   = 0x3D8; /* PostProcessing/RenderTexture host (+984) */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
};

/**
 * Verified Rewind & Standalone Blank Sandbox Launcher Signatures (Build-ID 74c3213a).
 * All entries are direct-call (non-patching) functions verified against clean libcocos2dcpp.so,
 * working identically on ARM64 devices and x86_64 Houdini emulators.
 */
struct GameplayRewindSignatures {
    static constexpr core::VerifiedEntry kCameraControllerReset{"CameraController::reset"};
    static constexpr core::VerifiedEntry kVisualHandlerApplyCamera{"GameSceneVisualControlHandler::applyCameraControl"};
    static constexpr core::VerifiedEntry kVisualHandlerApplySceneControl{"GameSceneVisualControlHandler::applySceneControl"};
    static constexpr core::VerifiedEntry kLogicChartSetTimingGroupHidden{"LogicChart::setTimingGroupHidden"};
    static constexpr core::VerifiedEntry kGameSceneCtor{"GameScene::GameScene"};
    static constexpr core::VerifiedEntry kGameLoadingSceneCreate{"GameLoadingScene::create"};
    static constexpr core::VerifiedEntry kDirectorGetInstance{"cocos2d::Director::getInstance"};
    static constexpr core::VerifiedEntry kDirectorReplaceScene{"cocos2d::Director::replaceScene"};
    static constexpr core::VerifiedEntry kOperatorNewPlt{"operator new@plt"};
    static constexpr core::VerifiedEntry kGameModelSetPaused{"GameModel::setPaused"};
};

/**
 * Verified In-Memory Chart Hot-Rebuild & GameScene::swapModel Signatures (Build-ID 74c3213a).
 * All 13 entries are direct-call (zero inline patching) functions verified against clean
 * libcocos2dcpp.so — works identically on ARM64 devices and x86_64 Houdini emulators.
 */
struct GameplayHotRebuildSignatures {
    static constexpr core::VerifiedEntry kAffTokenizerParse{"AffTokenizer::parse"};
    static constexpr core::VerifiedEntry kLogicChartCreate{"LogicChart::create"};
    static constexpr core::VerifiedEntry kGameModelCreate{"GameModel::create"};
    static constexpr core::VerifiedEntry kLayerCtor{"cocos2d::Layer::Layer"};
    static constexpr core::VerifiedEntry kTrackLayerInit{"TrackLayer::init"};
    static constexpr core::VerifiedEntry kGameSceneSwapModel{"GameScene::swapModel"};
    static constexpr core::VerifiedEntry kSongGetDifficulty{"Song::getDifficulty"};
    static constexpr core::VerifiedEntry kSongGetChartFlag{"Song::getChartFlag"};
    static constexpr core::VerifiedEntry kSongGetBpmBase{"Song::getBpmBase"};
    static constexpr core::VerifiedEntry kRefRetain{"cocos2d::Ref::retain"};
    static constexpr core::VerifiedEntry kRefRelease{"cocos2d::Ref::release"};
    static constexpr core::VerifiedEntry kRefAutorelease{"cocos2d::Ref::autorelease"};
    static constexpr core::VerifiedEntry kLogicChartGetFloorPosition{"LogicChart::getFloorPosition"};
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Verified cocos2d::network::HttpClient Read-Only Observation ABI (Build-ID 74c3213a).
 * Strictly read-only metadata observation (method, redacted URL without userinfo/query/fragment,
 * HTTP status code, succeed flag, elapsed_ms). Never reads headers/bodies or alters traffic.
 */
struct HttpClientOffsets {
    /* Verified in HttpClient::processResponse (0x0116533C) & curl init (0x010F32DC): */
    static constexpr size_t kRequestTypeOffset = 0x0C;      /* int32_t: 0=GET, 1=POST, 2=PUT, 3=DELETE */
    static constexpr size_t kRequestUrlOffset = 0x10;       /* GameStdString (libc++ SSO 24B) */
    static constexpr size_t kResponseRequestOffset = 0x10;  /* HttpRequest* _pHttpRequest */
    static constexpr size_t kResponseSucceedOffset = 0x18;  /* uint8_t _succeed */
    static constexpr size_t kResponseCodeOffset = 0x50;     /* int64_t _responseCode */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

struct HttpClientSignatures {
    static constexpr core::VerifiedEntry kSend{"cocos2d::network::HttpClient::send"};
    static constexpr core::VerifiedEntry kProcessResponse{"cocos2d::network::HttpClient::processResponse"};
};

/**
 * Verified Story Act/Part progress counter locked-entry gate sites (Build-ID 74c3213a).
 * Expected/replacement machine-code words live exclusively in each BindingProfile's
 * `code_patches["StoryProgress.hide_locked_entries"]` descriptor.
 */
struct StoryProgressSignatures {
    static constexpr core::VerifiedEntry kActSelectionProgressGate{"StoryProgress::act_selection_gate"};
    static constexpr core::VerifiedEntry kActOverviewProgressGate{"StoryProgress::act_overview_gate"};
    static constexpr core::VerifiedEntry kStoryPartProgressGate{"StoryProgress::part_progress_gate"};
};

/**
 * Verified Mod-Owned Custom Scene Factory & Director Stack ABI (Build-ID 74c3213a).
 * All entries are direct-call (zero inline patching), working identically on ARM64 and Houdini.
 * (Director scene stack offsets live in bindings/cocos312/node_abi.hpp::DirectorOffsets.)
 */
struct CustomSceneFactorySignatures {
#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    static constexpr size_t kSceneAllocSize = 0x2E8;      /* sizeof(cocos2d::Scene) verified at 0x0097A43C */
    static constexpr size_t kStartSceneAllocSize = 0x400; /* sizeof(StartScene) baseline 6.x; 0x420 on 7.3.1+ */
    static constexpr size_t kSceneInitSlot = 155;         /* +0x4D8 -> 0x00A62558 (Scene::init) */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

    static constexpr core::VerifiedEntry kSceneCtor{"cocos2d::Scene::Scene"};
    static constexpr core::VerifiedEntry kStartSceneCtor{"StartScene::StartScene"};
    static constexpr core::VerifiedEntry kDirectorPushScene{"cocos2d::Director::pushScene"};
    static constexpr core::VerifiedEntry kTextureCacheGet{"Gfx::texture_cache_get"};
    static constexpr core::VerifiedEntry kTextureCacheRemoveUnused{"cocos2d::TextureCache::removeUnusedTextures"};
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Verified Live SongDatabase / PackList Hot Registration & Scoped Custom-Song Routing ABI
 * (Build-ID 74c3213a). All 22 16-byte prologues verified against clean baseline libcocos2dcpp.so.
 */
struct LiveCatalogOffsets {
    static constexpr uintptr_t kGameManagerSingletonRva   = 0x019EB9A8; /* GameManager* global */
    static constexpr size_t kGameManagerCatalogueOffset   = 0x20;       /* SongDatabase* / Catalogue* (32) */

    /* SongDatabase / Catalogue (176B temp instance via 0x00CA04C8) */
    static constexpr size_t kTempCatalogueSize            = 176;
    static constexpr size_t kSongsOrderVectorOffset       = 0x00;       /* PointerVector<Song*> (24B) */
    static constexpr size_t kSongsByIdTreeOffset          = 0x18;       /* std::map<string, Song*> (24B) */
    static constexpr size_t kSongsByIdxTreeOffset         = 0x30;       /* std::map<int32, Song*> (24B) */
    static constexpr size_t kPacksOrderVectorOffset       = 0x48;       /* PointerVector<Pack*> (24B) */
    static constexpr size_t kPacksByIdTreeOffset          = 0x60;       /* std::map<string, Pack*> (24B; root +0x68) */
    static constexpr size_t kFavoritesByIdTreeOffset      = 0x90;       /* std::map<string, Song*> (24B; root +0x98) */

    /* Pack & Song & SongDifficulty */
    static constexpr size_t kPackOrdinalOffset            = 0x00;       /* uint32_t 1-based ordinal */
    static constexpr size_t kPackIdOffset                 = 0x08;       /* GameStdString (24B) */
    static constexpr size_t kSongIdOffset                 = 0x00;       /* GameStdString (24B) */
    static constexpr size_t kSongIdxOffset                = 0x18;       /* int32_t idx (sentinel -5005522) */
    static constexpr int32_t kSongNoIndexSentinel         = -5005522;
    static constexpr size_t kSongBgOffset                 = 0x100;      /* GameStdString (256) */
    static constexpr size_t kSongBgInverseOffset          = 0x118;      /* GameStdString */
    static constexpr size_t kSongPackPtrOffset            = 0x190;      /* Pack* (400) */
    static constexpr size_t kSongDiffPtrsOffset           = 0x228;      /* SongDifficulty* [5] (552) */
    static constexpr size_t kSongDiffPresentOffset        = 0x250;      /* uint8_t [5] (592) */
    static constexpr size_t kDiffUnlockPtrOffset          = 0x00;       /* UnlockCondition* (sizeof 104) */
    static constexpr size_t kUnlockObjectSize             = 104;
    static constexpr size_t kDiffBgOffset                 = 0x88;       /* GameStdString (136) */
    static constexpr size_t kDiffBgInverseOffset          = 0xA0;       /* GameStdString */
    static constexpr size_t kDiffRatingClassOffset        = 0x124;      /* int32_t (292) */

    /* SongListLayer & SongSelectionCell */
    static constexpr size_t kSongListStateHandleOffset    = 2344;       /* -> *handle + 72 = selected Pack* */
    static constexpr size_t kSongListSelectedPackOffset   = 72;
    static constexpr size_t kCellRatingClassOffset        = 0x4C8;      /* int32_t (1224) */
    static constexpr size_t kCellSongPtrOffset            = 0x4D0;      /* Song* (1232) */
    static constexpr size_t kCellFlagLockedOffset         = 0x4F0;      /* uint8_t (1264) */
    static constexpr size_t kFavoriteClosureCellOffset    = 0x08;       /* SongSelectionCell* */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

struct LiveCatalogSignatures {
    static constexpr core::VerifiedEntry kPackParser{"SongDatabase::parsePacklist"};
    static constexpr core::VerifiedEntry kCatalogueCtor{"SongDatabase::SongDatabase"};
    static constexpr core::VerifiedEntry kPackIdInsert{"SongDatabase::packsById::insert"};
    static constexpr core::VerifiedEntry kFileUtilsGetInstance{"cocos2d::FileUtils::getInstance"};
    static constexpr core::VerifiedEntry kSongParser{"SongDatabase::parseSonglist"};
    static constexpr core::VerifiedEntry kSongIdInsert{"SongDatabase::songsById::insert"};
    static constexpr core::VerifiedEntry kRbTreeBalance{"std::__tree_balance_after_insert"};
    static constexpr core::VerifiedEntry kClearIdTree{"SongDatabase::songsById::destroy"};
    static constexpr core::VerifiedEntry kClearIdxTree{"SongDatabase::songsByIdx::destroy"};
    static constexpr core::VerifiedEntry kAffPath{"Song::getAffPath"};
    static constexpr core::VerifiedEntry kPackImagePath{"Pack::imagePath"};
    static constexpr core::VerifiedEntry kPackSongs{"SongDatabase::packSongs"};
    static constexpr core::VerifiedEntry kPackClick{"SongSelectScene::onPackClick"};
    static constexpr core::VerifiedEntry kJacketPath{"Song::getJacketPath"};
    static constexpr core::VerifiedEntry kAudioPath{"Song::getAudioPath"};
    static constexpr core::VerifiedEntry kSongGetDifficulty{"Song::getDifficulty"};
    static constexpr core::VerifiedEntry kDiffUnlocked{"SongDifficulty::isUnlocked"};
    static constexpr core::VerifiedEntry kSongUnlocked{"Song::isUnlocked"};
    static constexpr core::VerifiedEntry kPackOwned{"UserData::isPackOwned"};
    static constexpr core::VerifiedEntry kPackOwnedByPtr{"UserData::isPackOwnedByPtr"};
    static constexpr core::VerifiedEntry kSongOwned{"UserData::isSongOwned"};
    static constexpr core::VerifiedEntry kFavoriteClick{"SongSelectionCell::onFavoriteClick"};
    static constexpr core::VerifiedEntry kFavoriteAdd{"SongDatabase::addFavorite"};
    static constexpr core::VerifiedEntry kFavoriteRemove{"SongDatabase::removeFavorite"};
    static constexpr core::VerifiedEntry kCellUpdate{"SongSelectionCell::setSong"};
    static constexpr core::VerifiedEntry kUnlockCtor{"SongUnlockCondition::SongUnlockCondition"};
    static constexpr core::VerifiedEntry kListUpdate{"SongListLayer::updateSongList"};
    static constexpr core::VerifiedEntry kListDestroy{"SongListLayer::~SongListLayer"};
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
// Verified native settings and pause menu ABI (Build-ID 74c3213a).
struct NativeMenuOffsets {
    /* SettingsLayerV2::createMainContentBase caller return RVAs */
    static constexpr uintptr_t kGameplayTitleReturnRva    = 0x0185B330; /* after F9032C Gameplay header */
    static constexpr uintptr_t kGameplayPageReturnRva     = 0x0185C718; /* after E73834 Gameplay page */

    /* Auto-calibration & performance dialog tab-index instruction RVAs (baseline: Audio=1, Visual=2) */
    static constexpr uintptr_t kAutoCalAudioIdxWordRva    = 0x007E3160; /* mov w1, #1  -> 0x52800021 */
    static constexpr uint32_t  kAutoCalAudioIdxOrigWord   = 0x52800021u;
    static constexpr uintptr_t kPerfVisualIdxWordRva      = 0x012DEB10; /* mov w1, #2  -> 0x52800041 */
    static constexpr uint32_t  kPerfVisualIdxOrigWord     = 0x52800041u;
    static constexpr uintptr_t kPerfVisualPagePtrWordRva  = 0x012DEB68; /* ldr x0, [x19, #0x10] -> 0xF9400A60 */
    static constexpr uint32_t  kPerfVisualPagePtrOrigWord = 0xF9400A60u;

    /* PauseOverlay fields written by 0x0181A0CC / 0x0179ECD8 */
    static constexpr size_t kPauseOverlayInteractiveOffset = 0x2D8; /* +0x2D8: uint8_t interactive flag */
    static constexpr size_t kPauseOverlayRootOffset       = 752; /* +0x2F0: PauseOverlay.csb root */
    static constexpr size_t kPauseOverlayResumeBtnOffset  = 760; /* +0x2F8: resume ui::Button* */
    static constexpr size_t kPauseOverlayRetryBtnOffset   = 768; /* +0x300: retry ui::Button* */
    static constexpr size_t kPauseOverlayQuitBtnOffset    = 776; /* +0x308: quit ui::Button* */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

struct NativeMenuSignatures {
    static constexpr core::VerifiedEntry kSettingsTabTitle{"SettingsLayerV2::addTabTitle"};
    static constexpr core::VerifiedEntry kSettingsTabContent{"SettingsLayerTabContent::create"};
    static constexpr core::VerifiedEntry kSettingsPageAppend{"SettingsLayerV2::appendPage"};
    static constexpr core::VerifiedEntry kSettingsRowFactory{"SettingsLayerV2TextToggle::create"};
    static constexpr core::VerifiedEntry kSettingsCreate{"SettingsLayerV2::create"};
    static constexpr core::VerifiedEntry kSettingsVecPushBack{"cocos2d::Vector<SettingsWidget>::pushBack"};
    static constexpr core::VerifiedEntry kPauseOverlayCtor{"PauseLayer::createOverlay"};
    static constexpr core::VerifiedEntry kWidgetAddTouchListener{"cocos2d::ui::Widget::addTouchEventListener"};
    static constexpr core::VerifiedEntry kWidgetUpdateSizeAndPosition{"cocos2d::ui::Widget::updateSizeAndPosition"};
    static constexpr core::VerifiedEntry kButtonCreate{"cocos2d::ui::Button::create"};
    static constexpr core::VerifiedEntry kButtonSetTitleText{"cocos2d::ui::Button::setTitleText"};
    static constexpr core::VerifiedEntry kButtonSetTitleFontName{"cocos2d::ui::Button::setTitleFontName"};
    static constexpr core::VerifiedEntry kButtonSetTitleFontSize{"cocos2d::ui::Button::setTitleFontSize"};
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
// Verified gameplay clock and relaunch ABI (Build-ID 74c3213a).
struct GameplayTimelineOffsets {
    static constexpr size_t kGameSceneMidStartMsOffset    = 0x4B4; /* int32_t start_ms written on relaunch */
    static constexpr size_t kClockOriginOffset            = 0x10;  /* int32_t real-time origin ms */
    static constexpr size_t kClockCurrentOffset           = 0x20;  /* int32_t elapsed stamp */
    static constexpr size_t kClockReferenceOffset         = 0x24;  /* int32_t arrival/paused reference */
    static constexpr size_t kClockOffsetField             = 0x28;  /* int32_t chart offset */
    static constexpr size_t kClockFrozenOffset            = 0x2C;  /* uint8_t frozen/paused */
    static constexpr size_t kClockArrivedOffset           = 0x2D;  /* uint8_t arrived */
    static constexpr size_t kClockSeekOffset              = 0x34;  /* int32_t persistent seek target */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

struct GameplayTimelineSignatures {
    static constexpr core::VerifiedEntry kClockUpdate{"GameTimeline::updateClock"};
    static constexpr core::VerifiedEntry kGameRelaunch{"GameScene::relaunch"};
    static constexpr core::VerifiedEntry kGameModelSeek{"GameModel::seek"};
    static constexpr core::VerifiedEntry kLogicChartCreate{"LogicChart::create"};
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Verified Partner & Polymorphic CharacterAbility Virtual Seam Table (Build-ID 74c3213a).
 * 100% VTable-based (zero inline patching; works identically on ARM64, Houdini, and iOS).
 */
struct PartnerAbilitySeams {
    static constexpr size_t kBackgroundCharExpectedSlots   = 198;
    static constexpr size_t kBackgroundCharSetCharSlot     = 197; /* +0x628 (0x00779AEC) */
    static constexpr size_t kCharacterAbilityExpectedSlots = 34;
    static constexpr size_t kAbilityGetGaugeTypeSlot       = 11;  /* +0x058 (0x0177DBFC) */
    static constexpr size_t kAbilityGetGaugeVisualSlot     = 12;  /* +0x060 (0x011E1CF8) */
    static constexpr size_t kAbilityGetExtraLostDamageSlot = 18;  /* +0x090 (0x00FE4ED8) */
    static constexpr size_t kAbilityGetDrainIntervalSlot   = 31;  /* +0x0F8 (0x00F9A24C) */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

/**
 * Verified Native VNScript* Command Hierarchy & VNScene Seams (Build-ID 74c3213a).
 * The 17 concrete VNScriptElement subclasses have their execute method at slot 2.
 */
struct StoryVnCommandSeams {
    static constexpr std::string_view kBuildId = "74c3213a586506c8178cce7b5e21e6abe2cc01df";
#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
    static constexpr size_t kVnCommandExpectedSlots   = 3;
    static constexpr size_t kVnCommandExecuteSlot     = 2;     /* +0x10 */
    static constexpr size_t kVnSayTextOffset          = 0x10;  /* GameStdString dialogue text (verified 0xFE0FA0) */
    static constexpr size_t kVnPlayGameSongIdOffset   = 0x10;  /* GameStdString song ID (verified 0x14EED08) */
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

    static constexpr std::array<std::string_view, 17> kVnCommandClasses = {
        "VNScriptAuto",
        "VNScriptAutoLegacy",
        "VNScriptHide",
        "VNScriptHideTextBox",
        "VNScriptMove",
        "VNScriptPlay",
        "VNScriptPlayGame",
        "VNScriptSay",
        "VNScriptSayLegacy",
        "VNScriptScale",
        "VNScriptShow",
        "VNScriptStop",
        "VNScriptStopGame",
        "VNScriptUnloadTextures",
        "VNScriptVolume",
        "VNScriptVolumeGame",
        "VNScriptWait",
    };
};

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Verified CourseSelectScene / CourseGameResultScene Virtual Seam Table (Build-ID 74c3213a).
 * 100% VTable-based (zero inline patching; works identically on ARM64, Houdini, and iOS).
 */
struct CourseModeSeams {
    static constexpr std::string_view kBuildId = "74c3213a586506c8178cce7b5e21e6abe2cc01df";
    static constexpr size_t kCourseSelectExpectedSlots     = 184; /* vtable=0x191f6c0 */
    static constexpr size_t kCourseSelectInitSlot          = 155; /* +0x4D8 (0x00834704) */
    static constexpr size_t kCourseSelectUpdateSlot        = 119; /* +0x3B8 (0x00a20594) */
    static constexpr size_t kCourseCardExpectedSlots       = 161; /* vtable=0x1910928 */
    static constexpr size_t kCourseCardInitSlot            = 155; /* +0x4D8 (0x00e59d30) */
    static constexpr size_t kCourseResultExpectedSlots     = 162; /* vtable=0x18d9a48 */
    static constexpr size_t kCourseResultOnEnterSlot       = 97;  /* +0x308 (0x00fe7dec) */
    static constexpr size_t kCourseResultInitSlot          = 155; /* +0x4D8 (0x00b14214) */
    static constexpr size_t kParallelEventExpectedSlots    = 197; /* vtable=0x194b1b8 */
    static constexpr size_t kParallelResultExpectedSlots   = 162; /* vtable=0x18bdbe8 */
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

/**
 * Required P0 classes whose presence validates resolver health on startup.
 */
inline constexpr std::array<std::string_view, 5> kRequiredP0Targets = {
    CoreTargetNames::kAppDelegate,
    CoreTargetNames::kCocosFileUtils,
    CoreTargetNames::kGameScene,
    CoreTargetNames::kSettingsLayerV2,
    CoreTargetNames::kAudioManager,
};

} // namespace ark::bindings
