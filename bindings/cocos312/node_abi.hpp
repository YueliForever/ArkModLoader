#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "ark/core/signature_resolver.hpp"

namespace ark::bindings {

#ifndef ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS
/**
 * Device-verified Cocos2d-x 3.12 cocos2d::Node ABI (161-slot vtable).
 * Cross-verified against clean baseline Build-ID 74c3213a586506c8178cce7b5e21e6abe2cc01df
 * and device-tested practice_ui.h / specialscene.cpp.
 *
 * Baseline fallback schema only: `runtime/` modules MUST access layout offsets, vtable slots,
 * and data RVAs dynamically through `ResolvedBindings` / `bindings/game/views/`.
 */
struct CocosNodeOffsets {
    static constexpr size_t kRefCount          = 0x08;  /* uint32_t _referenceCount */
    static constexpr size_t kRotation3D        = 0x0C;  /* Vec3 {float x, y, z} (slot[47] 0x1487468) */
    static constexpr size_t kScaleX            = 0x2C;  /* float (slot[10/11] 0x167B3C8 / 0xCA528C) */
    static constexpr size_t kScaleY            = 0x30;  /* float (slot[12/13] 0xFFF75C / 0xB69B14) */
    static constexpr size_t kScaleZ            = 0x34;  /* float (slot[14/15] 0x11D95DC / 0x1126F50) */
    static constexpr size_t kPosition          = 0x38;  /* Vec2 {float x, y} */
    static constexpr size_t kPositionZ         = 0x40;  /* float _positionZ (slot[31] 0x132a290) */
    static constexpr size_t kSkewX             = 0x44;  /* float _skewX (slot[33/34] 0x15A3610 / 0x16D01D8) */
    static constexpr size_t kSkewY             = 0x48;  /* float _skewY (slot[35/36] 0x0B5A990 / 0x0992E64) */
    static constexpr size_t kAnchorInPoints    = 0x4C;  /* Vec2 {float x, y} (slot[39]) */
    static constexpr size_t kAnchorPoint       = 0x54;  /* Vec2 {float x, y} (slot[38]) */
    static constexpr size_t kContentSize       = 0x5C;  /* Size {float w, h} (slot[41]) */
    static constexpr size_t kChildrenPtr       = 0x140; /* Vector<Node*>* -> {Node** begin, end} (slot[68/70]) */
    static constexpr size_t kParent            = 0x148; /* Node* _parent (slot[72]) */
    static constexpr size_t kTag               = 0x158; /* int32_t _tag (slot[83/84] 0x1340CAC / 0x0EA6D80) */
    static constexpr size_t kName              = 0x160; /* GameStdString _name (slot[85/86]) */
    static constexpr size_t kGLProgramState    = 0x190; /* GLProgramState* */
    static constexpr size_t kVisible           = 0x1C1; /* bool _visible (slot[43]) */
    static constexpr size_t kIgnoreAnchorPoint = 0x1C2; /* bool _ignoreAnchorPointForPosition (slot[60]) */
    static constexpr size_t kDisplayedOpacity  = 0x1D0; /* uint8_t _displayedOpacity (slot[141] 0x1720D58) */
    static constexpr size_t kRealOpacity       = 0x1D1; /* uint8_t _realOpacity (slot[140] 0xA020C8) */
    static constexpr size_t kDisplayedColor    = 0x1D2; /* Color3B _displayedColor (slot[147] 0x138DA28) */
    static constexpr size_t kRealColor         = 0x1D5; /* Color3B _realColor (slot[146] 0x090DF14) */
    static constexpr size_t kCascadeColor      = 0x1D8; /* bool _cascadeColorEnabled (slot[150/151]) */
    static constexpr size_t kCascadeOpacity    = 0x1D9; /* bool _cascadeOpacityEnabled (slot[144/145]) */
    static constexpr size_t kCameraMask        = 0x1DA; /* uint16_t _cameraMask (slot[154] 0x13741F4) */
};

struct CocosNodeSlots {
    static constexpr size_t kExpectedSlotCount = 161;
    static constexpr size_t kSetLocalZOrder    = 3;   /* +0x018: setLocalZOrder(int) (0xB5B1CC) */
    static constexpr size_t kGetLocalZOrder    = 6;   /* +0x030: getLocalZOrder() (0x1618E6C) */
    static constexpr size_t kSetGlobalZOrder   = 8;   /* +0x040: setGlobalZOrder(float) (0x1525E34) */
    static constexpr size_t kSetScaleX         = 10;  /* +0x050: setScaleX(float) (0x167B3C8) */
    static constexpr size_t kGetScaleX         = 11;  /* +0x058: getScaleX() (0xCA528C) */
    static constexpr size_t kSetScaleY         = 12;  /* +0x060: setScaleY(float) (0xFFF75C) */
    static constexpr size_t kGetScaleY         = 13;  /* +0x068: getScaleY() (0xB69B14) */
    static constexpr size_t kSetScaleZ         = 14;  /* +0x070: setScaleZ(float) (0x11D95DC) */
    static constexpr size_t kGetScaleZ         = 15;  /* +0x078: getScaleZ() (0x1126F50) */
    static constexpr size_t kSetScale          = 16;  /* +0x080: setScale(float) (0x1818624) */
    static constexpr size_t kSetScaleXY        = 18;  /* +0x090: setScale(float x, float y) (0xD7AC58) */
    static constexpr size_t kSetPosition       = 19;  /* +0x098: setPosition(const Vec2&) (0x81E080) */
    static constexpr size_t kSetPositionX      = 23;  /* +0x0B8 */
    static constexpr size_t kGetPositionX      = 24;  /* +0x0C0 (0xB0C2B0) */
    static constexpr size_t kSetPositionY      = 25;  /* +0x0C8 */
    static constexpr size_t kGetPositionY      = 26;  /* +0x0D0 (0xC3D63C) */
    static constexpr size_t kSetPosition3D     = 27;  /* setPosition3D(const Vec3&) (0xFAA83C) */
    static constexpr size_t kSetSkewX          = 33;  /* +0x108: setSkewX(float) (0x15A3610) */
    static constexpr size_t kGetSkewX          = 34;  /* +0x110: getSkewX() (0x16D01D8) */
    static constexpr size_t kSetSkewY          = 35;  /* +0x118: setSkewY(float) (0x0B5A990) */
    static constexpr size_t kGetSkewY          = 36;  /* +0x120: getSkewY() (0x0992E64) */
    static constexpr size_t kSetAnchorPoint    = 37;  /* +0x128: setAnchorPoint(const Vec2&) (0xA55424) */
    static constexpr size_t kSetContentSize    = 40;  /* +0x140: setContentSize(const Size&) (0xA0CD0C) */
    static constexpr size_t kSetVisible        = 42;  /* +0x150: setVisible(bool) (0xF82CFC) */
    static constexpr size_t kIsVisible         = 43;  /* +0x158: isVisible() (0xC9B3AC) */
    static constexpr size_t kSetRotation       = 44;  /* +0x160: setRotation(float) (0x12B6D20) */
    static constexpr size_t kGetRotation       = 45;  /* +0x168: getRotation() (0x11291F8) */
    static constexpr size_t kSetRotation3D     = 46;  /* +0x170: setRotation3D(const Vec3&) (0x10ABA18) */
    static constexpr size_t kGetRotation3D     = 47;  /* +0x178: getRotation3D() (0x1487468) */
    static constexpr size_t kSetIgnoreAnchor   = 58;  /* +0x1D0: setIgnoreAnchorPointForPosition(bool) */
    static constexpr size_t kIsIgnoreAnchor    = 60;  /* +0x1E0: isIgnoreAnchorPointForPosition() (0x963EEC) */
    static constexpr size_t kAddChild          = 61;  /* +0x1E8: addChild(Node*) (0x159D080) */
    static constexpr size_t kAddChildZOrder    = 62;  /* +0x1F0: addChild(Node*, int localZOrder) (0xF2A004) */
    static constexpr size_t kGetChildByTag     = 65;  /* +0x208: getChildByTag(int) (0x182BEC0) */
    static constexpr size_t kGetChildByName    = 66;  /* +0x210: getChildByName(const std::string&) (0xE26164) */
    static constexpr size_t kGetChildren       = 68;  /* +0x220: getChildren() (0x16C15A4) */
    static constexpr size_t kGetChildrenCount  = 70;  /* +0x230: getChildrenCount() (0x81DA64) */
    static constexpr size_t kGetParent         = 72;  /* +0x240: getParent() (0x118B48C) */
    static constexpr size_t kRemoveFromParent  = 74;  /* +0x250: removeFromParent() -> cleanup=true (0x179D23C) */
    static constexpr size_t kRemoveWithCleanup = 75;  /* +0x258: removeFromParentAndCleanup(bool) (0x1345B34) */
    static constexpr size_t kRemoveChild       = 76;  /* +0x260: removeChild(Node*, bool cleanup) (0x13A3A28) */
    static constexpr size_t kRemoveAllChildren = 79;  /* +0x278: removeAllChildren() (0x128EA70) */
    static constexpr size_t kRemoveAllCleanup  = 80;  /* +0x280: removeAllChildrenWithCleanup(bool) (0x0DB5388) */
    static constexpr size_t kGetTag            = 83;  /* +0x298: getTag() (0x1340CAC) */
    static constexpr size_t kSetTag            = 84;  /* +0x2A0: setTag(int) (0x0EA6D80) */
    static constexpr size_t kGetName           = 85;  /* +0x2A8: getName() (0x0B0E92C) */
    static constexpr size_t kSetName           = 86;  /* +0x2B0: setName(const std::string&) (0x0A84890) */
    static constexpr size_t kOnEnter            = 96;  /* +0x300: onEnter() (0xE2AEE8, before transition opens!) */
    static constexpr size_t kOnEnterTransFinish = 97;  /* +0x308: onEnterTransitionDidFinish() (0xCED4A8) */
    static constexpr size_t kOnExit             = 98;  /* +0x310: onExit() (0x125C548, after transition closes!) */
    static constexpr size_t kOnExitTransStart   = 99;  /* +0x318: onExitTransitionDidStart() (0x872058) */
    static constexpr size_t kCleanup            = 100; /* +0x320: cleanup() (0x9CB204, before scene destruction!) */
    static constexpr size_t kVisit              = 103; /* +0x338: visit(Renderer*, const Mat4&, uint32_t) */
    static constexpr size_t kUpdate             = 119; /* +0x3B8: update(float dt) */
    static constexpr size_t kSetNodeToParentTransform = 125; /* +0x3E8, copies Mat4 and marks updated (0x93B138) */
    static constexpr size_t kGetNodeToWorldTransform = 130; /* +0x410, Mat4 result through x8, tail-calls slot[123] with null ancestor (0x11872D8) */
    static constexpr size_t kGetOpacity         = 140; /* +0x460: getOpacity() (0xA020C8) */
    static constexpr size_t kGetDisplayedOpacity = 141; /* +0x468: getDisplayedOpacity() (0x1720D58) */
    static constexpr size_t kSetOpacity         = 142; /* +0x470: setOpacity(uint8_t) (0x16C4ED4) */
    static constexpr size_t kIsCascadeOpacity   = 144; /* +0x480: isCascadeOpacityEnabled() (0x0E07684) */
    static constexpr size_t kSetCascadeOpacity  = 145; /* +0x488: setCascadeOpacityEnabled(bool) (0x9D33E4) */
    static constexpr size_t kGetColor           = 146; /* +0x490: getColor() (0x090DF14) */
    static constexpr size_t kGetDisplayedColor  = 147; /* +0x498: getDisplayedColor() (0x138DA28) */
    static constexpr size_t kSetColor           = 148; /* +0x4A0: setColor(const Color3B&) (0x16CB008) */
    static constexpr size_t kIsCascadeColor     = 150; /* +0x4B0: isCascadeColorEnabled() (0x10AEE04) */
    static constexpr size_t kSetCascadeColor    = 151; /* +0x4B8: setCascadeColorEnabled(bool) (0x13331F0) */
    static constexpr size_t kSetCameraMask      = 154; /* +0x4D0: setCameraMask(uint16_t, bool) (0x13741F4) */
    static constexpr size_t kInit               = 155; /* +0x4D8: virtual bool init() (before frame 0!) */
};

/* Verified Cocos2d-x 3.12 ui::Widget (204 slots) & ui::Layout (214 slots) ABI (Build-ID 74c3213a) */
struct CocosWidgetSlots {
    static constexpr size_t kSetEnabled            = 171; /* +0x558: setEnabled(bool) (0x121B0C4, [this+0x312/0x313]) */
    static constexpr size_t kSetTouchEnabled       = 174; /* +0x570: setTouchEnabled(bool) (0x15CA1A0) */
    static constexpr size_t kIsTouchEnabled        = 175; /* +0x578: isTouchEnabled() (0x0775970, [this+0x370]) */
    static constexpr size_t kSetSwallowTouches     = 176; /* +0x580: setSwallowTouches(bool) (0x0A55128) */
    static constexpr size_t kIsSwallowTouches      = 177; /* +0x588: isSwallowTouches() (0x0A1F3F4, [this+0x371]) */
    static constexpr size_t kCreateCloneInstance   = 201; /* +0x648: createCloneInstance() (0x11DE044) */
    static constexpr size_t kCopySpecialProperties = 202; /* +0x650: copySpecialProperties(Widget*) (0x1333D1C) */
    static constexpr size_t kEnabledOffset             = 0x312;
    static constexpr size_t kIgnoreContentAdaptOffset  = 0x317;
    static constexpr size_t kCustomSizeWidthOffset     = 0x32C;
    static constexpr size_t kCustomSizeHeightOffset    = 0x330;
    static constexpr size_t kTouchEnabledOffset        = 0x370;
    static constexpr size_t kSwallowTouchesOffset      = 0x371;
    static constexpr size_t kTextFontNameOffset        = 0x498;
    static constexpr size_t kTextFontSizeOffset        = 0x4B0;
    static constexpr size_t kTextLabelRendererOffset   = 0x4B8;
    static constexpr size_t kTextTypeOffset            = 0x4C4;
    static constexpr size_t kButtonTitleRendererOffset = 0x4A8;
    static constexpr size_t kLabelCurrentTypeOffset    = 0x2B0;
    static constexpr size_t kLabelSetSystemFontSizeSlot = 169;        /* +0x548: Label::setSystemFontSize(float) */
    static constexpr size_t kLabelRequestSystemFontRefreshSlot = 171; /* +0x558: Label::requestSystemFontRefresh() */
};

struct CocosLayoutSlots {
    static constexpr size_t kSetClippingEnabled    = 204; /* +0x660: setClippingEnabled(bool) (0x1327CB8) */
    static constexpr size_t kIsClippingEnabled     = 205; /* +0x668: isClippingEnabled() (0x166248C, [this+0x535]) */
    static constexpr size_t kSetLayoutType         = 206; /* +0x670: setLayoutType(Layout::Type) (0x0E1B800) */
    static constexpr size_t kGetLayoutType         = 207; /* +0x678: getLayoutType() (0x13EA634, [this+0x538]) */
    static constexpr size_t kForceDoLayout         = 210; /* +0x690: forceDoLayout() (0x0B8AD8C) */
};

struct DirectorOffsets {
    static constexpr size_t kOpenGLView = 0xF0;           /* GLView* _openGLView (verified 0xE9501C) */
    /* Verified in Director::replaceScene (0x013475A8) & Director::pushScene (0x011B5CA8): */
    static constexpr size_t kRunningScene = 0x140;        /* cocos2d::Scene* _runningScene */
    static constexpr size_t kNextScene = 0x148;           /* cocos2d::Scene* _nextScene */
    static constexpr size_t kSendCleanupToScene = 0x150;  /* uint8_t _sendCleanupToScene */
    static constexpr size_t kScenesStackBegin = 0x158;    /* Scene** _scenesStack.begin */
    static constexpr size_t kScenesStackEnd = 0x160;      /* Scene** _scenesStack.end */
};

struct DirectorSlots {
    static constexpr size_t kExpectedSlotCount = 9;
    static constexpr size_t kMainLoop          = 7;   /* +0x038: DisplayLinkDirector::mainLoop() (0xFA19B4) */
};

struct GLViewImplSlots {
    static constexpr size_t kExpectedSlotCount       = 33;
    static constexpr size_t kGetDesignResolutionSize = 22; /* +0x0B0: const Size& getDesignResolutionSize() */
    static constexpr size_t kHandleTouchesBegin      = 28; /* +0x0E0 (0xAE59EC) */
    static constexpr size_t kHandleTouchesMove       = 29; /* +0x0E8 (0x1587B3C) */
    static constexpr size_t kHandleTouchesEnd        = 30; /* +0x0F0 (0x184DCD0) */
    static constexpr size_t kHandleTouchesCancel     = 31;
};

struct GLViewOffsets {
    /* 100% binary-verified from GLView::handleTouchesBegin (0xAE5CA4),
       getVisibleSize (0x10D1234), getVisibleOrigin (0xB5D8CC) & setScissorInPoints (0x17D6BB4) */
    static constexpr size_t kSurfaceWidth     = 0x0C; /* float _screenSize.width */
    static constexpr size_t kSurfaceHeight    = 0x10; /* float _screenSize.height */
    static constexpr size_t kDesignWidth      = 0x14; /* float _designResolutionSize.width */
    static constexpr size_t kDesignHeight     = 0x18; /* float _designResolutionSize.height */
    static constexpr size_t kViewportX        = 0x1C; /* float _viewPortRect.origin.x (MAY be < 0 in NO_BORDER!) */
    static constexpr size_t kViewportY        = 0x20; /* float _viewPortRect.origin.y (MAY be < 0 in NO_BORDER!) */
    static constexpr size_t kViewportWidth    = 0x24; /* float _viewPortRect.size.width */
    static constexpr size_t kViewportHeight   = 0x28; /* float _viewPortRect.size.height */
    static constexpr size_t kScaleX           = 0x48; /* float _scaleX */
    static constexpr size_t kScaleY           = 0x4C; /* float _scaleY */
    static constexpr size_t kResolutionPolicy = 0x50; /* int32_t _resolutionPolicy (1 == NO_BORDER) */
};

struct CocosDrawNodeOffsets {
    /* 100% binary-verified from DrawNode::init (0x119657c), DrawNode::onDraw (0x1544394),
       DrawNode::draw (0xF30540) and DrawNode::~DrawNode (0x1002180).
       Vertex stride = 20 bytes (V2F_C4B_T2F: float x,y + uint8 r,g,b,a + float u,v). */
    static constexpr size_t kBufferCapacity = 0x2B8; /* int32_t _bufferCapacity */
    static constexpr size_t kBufferCount    = 0x2BC; /* int32_t _bufferCount */
    static constexpr size_t kBufferPtr      = 0x2C0; /* V2F_C4B_T2F* _buffer (malloc/realloc/free) */
    static constexpr size_t kDirty          = 0x400; /* uint8_t _dirty */
};

struct CocosCameraOffsets {
    /* 100% binary-verified from CameraController::project (0x170f040) and
       cocos2d::Camera::projectGL (0x13a6448..0x13a6514). */
    static constexpr size_t kCameraControllerCameraPtr = 0x2A8; /* cocos2d::Camera* inside CameraController */
    static constexpr size_t kProjectionMat4            = 0x2A8; /* float[16] column-major Mat4 _projection */
    static constexpr size_t kViewMat4                  = 0x2E8; /* float[16] column-major Mat4 _view */
    static constexpr size_t kViewProjectionMat4        = 0x368; /* float[16] column-major Mat4 _viewProjection */
    static constexpr size_t kViewProjectionDirty       = 0x410; /* uint8_t _viewProjectionDirty */
    static constexpr size_t kCameraFlag                = 0x412; /* uint16_t passed to Node::visit by Scene::render at 0x17E2BCC */
};

struct AudioManagerOffsets {
    /* Verified from MainMenuScene Customize button click lambda (0x11BA4C4..0x11BA4E8)
       and AudioManager::playSfx (0x148d094) */
    static constexpr uintptr_t kGameManagerGlobalRva          = 0x19EB9A8; /* GameManager* in .bss (GOT 0x198B700) */
    static constexpr size_t    kAudioManagerFieldOffset       = 0x10;      /* AudioManager* inside GameManager */
    static constexpr size_t    kAudioProviderFieldOffset      = 0x2C0;     /* AudioProvider* inside AudioManager (0x148d094) */
    static constexpr size_t    kAudioProviderChannelGroupOff  = 0x18;      /* FMOD_CHANNELGROUP* inside AudioProviderFMODAndroid */
    static constexpr int       kDefaultClickSfxId             = 13;        /* 348 official UI button callers */
};

struct FmodProviderBgmAbi {
    /* From AudioProviderFMODAndroid::getBGMPosition (0x47ba4 in libfmodProvider.so). */
    static constexpr size_t kChannelVector       = 0x38;
    static constexpr size_t kChannelRecordSize   = 0x10;
    static constexpr size_t kChannelInRecord     = 0x08;
    static constexpr size_t kGetPositionCodeOff  = 0x20;
    static constexpr size_t kScheduledVoiceVector = 0x20;
    static constexpr size_t kScheduledVoiceRecordSize = 0x28;
    static constexpr size_t kScheduledVoiceSound = 0x18;
    static constexpr size_t kScheduledVoiceChannel = 0x20;
    static constexpr uint8_t kGetPositionCode[] = {
        0x08,0xa8,0xc3,0xa9,0xff,0x07,0x00,0xb9,0x4a,0x01,0x08,0xcb,
        0x3f,0x11,0x8a,0xeb,0xe2,0x01,0x00,0x54,0x08,0x11,0x09,0x8b,
        0x00,0x05,0x40,0xf9};
};
#endif // ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS

/**
 * 16-byte signature-verified Cocos2d-x 3.12 non-virtual engine factories (Build-ID 74c3213a).
 * All entries are checked by SignatureResolver before invocation; mismatches degrade safely.
 */
struct CocosFactorySignatures {
    static constexpr core::VerifiedEntry kDirectorGetInstance{"Director::getInstance"};
    static constexpr core::VerifiedEntry kFileUtilsGetInstance{"FileUtils::getInstance"};
    static constexpr core::VerifiedEntry kRefRetain{"Ref::retain"};
    static constexpr core::VerifiedEntry kRefRelease{"Ref::release"};
    static constexpr core::VerifiedEntry kCSLoaderCreateNode{"CSLoader::createNode"};
    static constexpr core::VerifiedEntry kSpriteCreate{"Sprite::create"};
    static constexpr core::VerifiedEntry kSpriteSetTexture{"Sprite::setTexture(file)"};
    static constexpr core::VerifiedEntry kImageViewLoadTexture{"ui::ImageView::loadTexture(file,type)"};
    static constexpr core::VerifiedEntry kShaderCreate{"GLProgram::create"};
    static constexpr core::VerifiedEntry kShaderSetFloat{"GLProgramState::setUniformFloat"};
    static constexpr core::VerifiedEntry kShaderSetVec2{"GLProgramState::setUniformVec2"};
    static constexpr core::VerifiedEntry kShaderSetVec4{"GLProgramState::setUniformVec4"};
    static constexpr core::VerifiedEntry kVisibleSize{"Director::getVisibleSize"};
    static constexpr core::VerifiedEntry kCurrentTimeMs{"Game::currentTimeMs"};
    static constexpr core::VerifiedEntry kSettingsRowFactory{"SettingsLayerV2::createRow"};
    static constexpr core::VerifiedEntry kSettingsTabContent{"SettingsLayerTabContent::create"};
    static constexpr core::VerifiedEntry kTextGetString{"ui::Text::getString"};
    static constexpr core::VerifiedEntry kTextSetString{"ui::Text::setString"};
    static constexpr core::VerifiedEntry kTextSetFontName{"ui::Text::setFontName"};
    static constexpr core::VerifiedEntry kSpriteCreateFile{"DeformableSprite::create(file,isFrame)"};
    static constexpr core::VerifiedEntry kWidgetAddTouchListener{"ui::Widget::addTouchEventListener"};
    static constexpr core::VerifiedEntry kUiButtonCreate{"ui::Button::create"};
    static constexpr core::VerifiedEntry kWidgetAddClickListener{"ui::Widget::addClickEventListener"};
    static constexpr core::VerifiedEntry kAudioPlaySfx{"AudioManager::playSfx"};
    static constexpr core::VerifiedEntry kDrawNodeCreate{"DrawNode::create"};
    /* In-place inverse called by Mat4::getInversed (0xF67B8C). Returns false for singular matrices. */
    static constexpr core::VerifiedEntry kMat4Invert{"Mat4::invert"};

    /* Universal Scene Graph & Widget Factories (verified on clean baseline 74c3213a) */
    static constexpr core::VerifiedEntry kNodeCreate{"Node::create"};
    static constexpr core::VerifiedEntry kCSLoaderGetInstance{"CSLoader::getInstance"};
    static constexpr core::VerifiedEntry kClippingNodeCreate{"ClippingNode::create"};
    static constexpr core::VerifiedEntry kClippingNodeCreateStencil{"ClippingNode::create(stencil)"};
    static constexpr core::VerifiedEntry kUiLayoutCreate{"ui::Layout::create"};
    static constexpr core::VerifiedEntry kUiScale9SpriteCreate{"ui::Scale9Sprite::create"};
    static constexpr core::VerifiedEntry kUiWidgetClone{"ui::Widget::clone"};

    /* Dynamic Standing Art, 3D Models & Gyroscope Sensor (verified on clean baseline 74c3213a) */
    static constexpr core::VerifiedEntry kSprite3DCreate{"Sprite3D::create()"};
    static constexpr core::VerifiedEntry kSprite3DCreateFile{"Sprite3D::create(modelPath)"};
    static constexpr core::VerifiedEntry kAccelerometerOnSensorChanged{"Cocos2dxAccelerometer::onSensorChanged"};
};

} // namespace ark::bindings
