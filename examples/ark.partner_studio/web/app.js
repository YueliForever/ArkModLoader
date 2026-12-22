/* ============================================================================
   搭档工坊 (ark.partner_studio) — Frontend Controller
   100% offline vanilla JS, zero external dependencies.
   Supports both in-game `window.arkWeb` and desktop preview mock mode.
   ============================================================================ */
(function () {
  'use strict';

  var VOICE_GROUPS = [
    { key: 'select', label: '角色选择 (Select)' },
    { key: 'greeting', label: '主菜单问候 (Greeting)' },
    { key: 'tap', label: '触摸交互 (Tap)' },
    { key: 'game_start', label: '开局技能横幅 (Game Start)' },
    { key: 'result_clear', label: '结算通关 (Clear)' },
    { key: 'result_fail', label: '结算失败 (Track Lost)' },
    { key: 'result_fr', label: '结算 Full Recall' },
    { key: 'result_pm', label: '结算 Pure Memory' }
  ];

  var appState = {
    version: 'dev',
    lang: 'zh-Hans',
    theme: 'light',
    sandbox_mode: 'offline',
    network_mode: 'offline',
    injection_allowed: true,
    spine_ready: false,
    toggles: {
      spine_enabled: true,
      interaction_enabled: true,
      voice_enabled: true,
      lip_sync_enabled: true,
      native_catalog_enabled: true
    },
    partners: [],
    selected_partner_id: '',
    skills: [],
    active_scene: 'MainMenuScene',
    drag_mode: false,
    drag_partner_id: '',
    drag_scene_key: 'default'
  };

  var activePartnerId = '';
  var activeTab = 'profile';
  var previewAwakened = false;
  var showHitZones = true;
  var deleteArmedId = '';

  // Interactive Diamond Icon Cropper state
  var cropState = {
    source: 'standing',
    img: null,
    imgUrl: '',
    cx: 0.5,
    cy: 0.35,
    zoom: 1.2,
    border: true,
    dragging: false,
    lastX: 0,
    lastY: 0
  };

  // ==================== Built-in Desktop Preview Fallback ====================
  function createDesktopPreviewMock() {
    var mockPartners = [
      {
        schema_version: 1,
        id: 'starlit_demo',
        native_id: 150,
        name: '星璃 · Starlit',
        title: 'Prism Resonance',
        description: '在玻璃碎片与星辉之间穿梭的自定义演示搭档（桌面预览数据）。',
        flavor_quote: '「每一次折射，都是未曾听见的旋律。」',
        skill_description: '星辉共鸣：每 50 连击回复回忆率并触发演出',
        awakened: false,
        char_type: 0,
        revision: 1,
        stats: { frag: 88, step: 102, over: 95 },
        assets: { standing: '', awakened: '', icon: '', cutin_image: '', cutin_sfx: '', icon_crop: { source: 'standing', cx: 0.5, cy: 0.35, scale: 1.2 } },
        preview_urls: {},
        dynamic_art: {
          enabled: true,
          backend: 'spine',
          spine: {
            model: '', atlas: '', scale: 1.0, skin: 'default', two_color_tint: true, lip_sync: true,
            animations: { idle: 'idle', greeting: 'greeting', select: 'select', result_clear: 'result_clear', result_fail: 'result_fail', tap: ['tap_01'] }
          },
          interaction: {
            touch_enabled: true, voice_enabled: true, cooldown_ms: 900,
            song_select_voice_chance: 0.35, song_select_voice_cooldown_ms: 2500, game_start_voice_enabled: true,
            hit_zones: [
              { id: 'head', x: 0.32, y: 0.08, w: 0.36, h: 0.24, motion: 'tap_head', voice_group: 'tap', cooldown_ms: 900 },
              { id: 'body', x: 0.28, y: 0.36, w: 0.44, h: 0.42, motion: 'tap_body', voice_group: 'greeting', cooldown_ms: 900 }
            ]
          }
        },
        voices: { select: [], greeting: [], tap: [], song_select: [], game_start: [], result_clear: [], result_fail: [], result_fr: [], result_pm: [] },
        transforms: { 'default': { x: 0, y: 0, scale: 1.0, rotation: 0.0 } },
        skill_bindings: [
          {
            mod_id: 'ark.partner_skill_demo',
            skill_id: 'ark.skill.starlight_resonance',
            enabled: true,
            config: { combo_step: 50, hp_bonus: 3.5, cutin_enabled: true, caption_style: '星辉共鸣' },
            mod_status: { mod_id: 'ark.partner_skill_demo', installed: true, enabled: true, awaiting_consent: false, pending_permissions: [] }
          }
        ]
      }
    ];
    var mockSkills = [
      {
        id: 'ark.skill.starlight_resonance',
        owner_mod_id: 'ark.partner_skill_demo',
        name: '星辉共鸣 (Starlight Resonance)',
        description: '离线演示技能：按配置连击间隔触发共鸣演出并回复回忆率。',
        requires_offline: true,
        config_schema: {
          type: 'object',
          properties: {
            combo_step: { type: 'integer', title: '连击触发间隔', default: 50, minimum: 10, maximum: 500, step: 10 },
            hp_bonus: { type: 'number', title: '共鸣回忆率回复 (+HP)', default: 3.5, minimum: 0, maximum: 20, step: 0.5 },
            cutin_enabled: { type: 'boolean', title: '启用 Cut-in 演出', default: true },
            caption_style: { type: 'string', title: '演出台词风格', enum: ['星辉共鸣', 'Starlight Resonance', '静谧闪耀'], default: '星辉共鸣' }
          }
        },
        mod_status: { mod_id: 'ark.partner_skill_demo', installed: true, enabled: true, awaiting_consent: false, pending_permissions: [] }
      }
    ];
    var selectedId = 'starlit_demo';
    var nextNid = 151;
    return {
      __mock: true,
      invoke: function (method, payload) {
        payload = payload || {};
        return new Promise(function (resolve, reject) {
          if (method === 'get_state') {
            resolve(Object.assign({}, appState, {
              spine_ready: true,
              partners: JSON.parse(JSON.stringify(mockPartners)),
              selected_partner_id: selectedId,
              skills: JSON.parse(JSON.stringify(mockSkills))
            }));
          } else if (method === 'create_partner') {
            var spec = payload.partner || payload;
            var id = (spec.id && String(spec.id).trim()) || ('custom_' + nextNid);
            var rec = JSON.parse(JSON.stringify(mockPartners[0]));
            rec.id = id;
            rec.native_id = nextNid++;
            rec.name = spec.name || id;
            rec.title = spec.title || '';
            rec.flavor_quote = spec.flavor_quote || '';
            rec.skill_bindings = [];
            mockPartners.push(rec);
            resolve({ ok: true, id: rec.id, native_id: rec.native_id, partner: rec });
          } else if (method === 'update_partner') {
            var p = mockPartners.find(function (x) { return x.id === payload.partner_id; });
            if (!p) return reject(new Error('not found'));
            Object.assign(p, payload.patch || {});
            resolve({ ok: true, id: p.id, partner: p });
          } else if (method === 'delete_partner') {
            mockPartners = mockPartners.filter(function (x) { return x.id !== payload.partner_id; });
            if (selectedId === payload.partner_id) selectedId = '';
            resolve({ ok: true });
          } else if (method === 'select_partner') {
            selectedId = payload.partner_id || '';
            resolve({ ok: true, selected_partner_id: selectedId });
          } else if (method === 'set_transform' || method === 'preview_transform' || method === 'reset_transform') {
            var tp = mockPartners.find(function (x) { return x.id === payload.partner_id; });
            if (tp) {
              tp.transforms = tp.transforms || {};
              var sk = payload.scene_key || 'default';
              tp.transforms[sk] = method === 'reset_transform'
                ? { x: 0, y: 0, scale: 1, rotation: 0 }
                : { x: Number(payload.offset_x || 0), y: Number(payload.offset_y || 0), scale: Number(payload.scale || 1), rotation: Number(payload.rotation || 0) };
            }
            resolve({ ok: true, partner: tp });
          } else if (method === 'enter_native_drag_mode') {
            appState.drag_mode = true;
            appState.drag_partner_id = payload.partner_id || '';
            appState.drag_scene_key = payload.scene_key || 'default';
            renderAll();
            resolve({ ok: true, drag_mode: true });
          } else if (method === 'exit_native_drag_mode') {
            appState.drag_mode = false;
            renderAll();
            resolve({ ok: true, committed: payload.commit !== false });
          } else if (method === 'save_cropped_icon') {
            var cp = mockPartners.find(function (x) { return x.id === payload.partner_id; });
            if (cp) {
              cp.preview_urls = cp.preview_urls || {};
              cp.preview_urls.icon = payload.png_base64;
              cp.assets.icon = 'icon.png';
            }
            resolve({ ok: true, preview_url: payload.png_base64, partner: cp });
          } else if (method === 'set_skill_binding') {
            var sp = mockPartners.find(function (x) { return x.id === payload.partner_id; });
            if (sp) {
              sp.skill_bindings = sp.skill_bindings || [];
              var b = sp.skill_bindings.find(function (x) { return x.skill_id === payload.skill_id; });
              if (!b) { b = { mod_id: payload.mod_id || '', skill_id: payload.skill_id, enabled: true, config: {} }; sp.skill_bindings.push(b); }
              b.enabled = payload.enabled !== false;
              if (payload.config) b.config = payload.config;
            }
            resolve({ ok: true, partner: sp });
          } else {
            resolve({ ok: true, preview_mock: true, method: method });
          }
        });
      },
      on: function () {},
      ready: function () {},
      close: function () {}
    };
  }

  var bridge = null;
  function getBridge() {
    if (bridge) return bridge;
    if (window.arkWeb && !window.arkWeb.__previewMode) {
      bridge = window.arkWeb;
    } else if (window.arkWeb && window.arkWeb.__previewMode) {
      var mock = createDesktopPreviewMock();
      window.__arkMockHandlers = window.__arkMockHandlers || {};
      ['get_state', 'create_partner', 'update_partner', 'delete_partner', 'select_partner',
       'set_transform', 'preview_transform', 'reset_transform', 'enter_native_drag_mode',
       'exit_native_drag_mode', 'save_cropped_icon', 'set_skill_binding'].forEach(function (m) {
        window.__arkMockHandlers[m] = function (pl) { return mock.invoke(m, pl); };
      });
      bridge = mock;
    } else {
      bridge = createDesktopPreviewMock();
    }
    return bridge;
  }

  function invoke(method, payload) {
    return getBridge().invoke(method, payload || {});
  }

  // ==================== Helpers ====================
  function $(id) { return document.getElementById(id); }

  function setStatus(text, isErr) {
    var el = $('statusText');
    if (!el) return;
    el.textContent = String(text || '就绪');
    el.style.color = isErr ? 'var(--err)' : 'var(--text)';
  }

  function flashStageToast(text) {
    var el = $('stageFxToast');
    if (!el) return;
    el.textContent = text;
    el.style.display = 'block';
    clearTimeout(flashStageToast._t);
    flashStageToast._t = setTimeout(function () { el.style.display = 'none'; }, 1800);
  }

  function getActivePartner() {
    var list = appState.partners || [];
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === activePartnerId) return list[i];
    }
    if (list.length > 0) {
      activePartnerId = list[0].id;
      return list[0];
    }
    activePartnerId = '';
    return null;
  }

  function getPartnerTransform(p) {
    var tfs = (p && p.transforms) || {};
    var tf = tfs['default'] || tfs['main_menu'] || { x: 0, y: 0, scale: 1, rotation: 0 };
    return {
      offset_x: Number(tf.x != null ? tf.x : (tf.offset_x || 0)),
      offset_y: Number(tf.y != null ? tf.y : (tf.offset_y || 0)),
      scale: Number(tf.scale != null ? tf.scale : 1.0),
      rotation: Number(tf.rotation != null ? tf.rotation : 0.0)
    };
  }

  function applyTheme(theme) {
    appState.theme = theme === 'dark' ? 'dark' : 'light';
    document.body.classList.toggle('theme-dark', appState.theme === 'dark');
    var btn = $('btnTheme');
    if (btn) btn.textContent = appState.theme === 'dark' ? '☀' : '☾';
  }

  function refreshState(keepSelection) {
    return invoke('get_state', {}).then(function (st) {
      if (st && typeof st === 'object') {
        appState = st;
        if (!keepSelection && !activePartnerId && appState.selected_partner_id) {
          activePartnerId = appState.selected_partner_id;
        }
        applyTheme(appState.theme || 'light');
        renderAll();
      }
      return st;
    }).catch(function (err) {
      setStatus('刷新失败: ' + String(err && err.message || err), true);
    });
  }

  // ==================== Rendering ====================
  function renderHeader() {
    var modePill = $('pillMode');
    var spinePill = $('pillSpine');
    var banner = $('isolationBanner');
    var sb = appState.sandbox_mode || 'standard';
    var net = appState.network_mode || 'official';

    if (appState.injection_allowed) {
      modePill.className = 'status-pill pill-ok';
      modePill.textContent = (net === 'community') ? '社区服 · 原生注入已就绪' : '离线沙盒 · 原生注入已就绪';
      banner.style.display = 'none';
    } else {
      modePill.className = 'status-pill pill-warn';
      modePill.textContent = (sb === 'standard' && net === 'official') ? '标准官方服 · 零污染隔离' : '原生角色注入已关闭';
      banner.style.display = 'block';
      banner.textContent = (sb === 'standard' && net === 'official')
        ? '当前为标准/官方服模式：你可以在此自由编辑、裁切和打包自定义搭档；为保证零账号污染，原生角色选择器注入与技能数值仅在「离线沙盒」或「社区服」生效。'
        : '已在「动态与语音 → 全局独立开关」中关闭原生角色选择器注入，自定义搭档不会挂载到原生角色表。';
    }

    if (appState.spine_ready) {
      spinePill.className = 'status-pill pill-ok';
      spinePill.textContent = 'Spine 4.2.43 就绪';
    } else {
      spinePill.className = 'status-pill';
      spinePill.textContent = 'Spine 静态回退';
    }

    var count = (appState.partners || []).length;
    $('statsText').textContent = count + ' 位自定义搭档' + (appState.selected_partner_id ? (' · 当前选中: ' + appState.selected_partner_id) : '');
  }

  function renderPartnerRail() {
    var rail = $('partnerRail');
    rail.innerHTML = '';
    var list = appState.partners || [];
    if (!list.length) {
      var empty = document.createElement('span');
      empty.className = 'muted-xs';
      empty.textContent = '暂无自定义搭档，点击右上角「+ 新建搭档」开始创作';
      rail.appendChild(empty);
      return;
    }
    list.forEach(function (p) {
      var item = document.createElement('div');
      var isAct = p.id === activePartnerId;
      var isSel = p.id === appState.selected_partner_id;
      item.className = 'rail-item' + (isAct ? ' active' : '') + (isSel ? ' is-selected' : '');
      item.onclick = function () {
        activePartnerId = p.id;
        deleteArmedId = '';
        renderAll();
        loadCropperImageFromPartner(p);
      };

      var dia = document.createElement('div');
      dia.className = 'rail-diamond';
      var iconUrl = (p.preview_urls && (p.preview_urls.icon || p.preview_urls.standing)) || '';
      if (iconUrl) {
        var img = document.createElement('img');
        img.src = iconUrl;
        dia.appendChild(img);
      } else {
        var sp = document.createElement('span');
        sp.textContent = (p.name || p.id || '?').charAt(0).toUpperCase();
        dia.appendChild(sp);
      }

      var meta = document.createElement('div');
      var nm = document.createElement('div');
      nm.className = 'rail-name';
      nm.textContent = (isSel ? '★ ' : '') + (p.name || p.id);
      var sub = document.createElement('div');
      sub.className = 'rail-sub';
      sub.textContent = '#' + (p.native_id || 0);
      meta.appendChild(nm);
      meta.appendChild(sub);

      item.appendChild(dia);
      item.appendChild(meta);
      rail.appendChild(item);
    });
  }

  // ==================== Portrait & Hit-Zone Preview ====================
  function calDesignScale() {
    var v = appState.viewport || {};
    var w = Number(v.width) || 1280;
    var h = Number(v.height) || 720;
    var canvas = $('calGestureCanvas');
    var rect = canvas ? canvas.getBoundingClientRect() : null;
    return {
      x: ((rect && rect.width) || window.innerWidth || 1280) / w,
      y: ((rect && rect.height) || window.innerHeight || 720) / h
    };
  }

  function renderStage(p) {
    var portraitFrame = $('stagePortraitFrame');
    var artImg = $('stageArtImg');
    var placeholder = $('stageArtPlaceholder');
    var zonesBox = $('stageHitZones');
    var diaImg = $('stageDiamondImg');
    var diaFb = $('stageDiamondFallback');

    if (!p) {
      if (portraitFrame) portraitFrame.style.display = 'none';
      artImg.style.display = 'none';
      placeholder.style.display = 'flex';
      $('placeholderName').textContent = '暂无搭档';
      zonesBox.innerHTML = '';
      diaImg.style.display = 'none';
      diaFb.style.display = 'inline';
      $('stagePartnerName').textContent = '—';
      $('stageNativeId').textContent = '#—';
      $('stagePartnerQuote').textContent = '';
      $('btnSelectPartner').disabled = true;
      $('btnEnterNativeDrag').disabled = true;
      $('btnExportArchive').disabled = true;
      return;
    }

    $('btnSelectPartner').disabled = false;
    $('btnEnterNativeDrag').disabled = false;
    $('btnExportArchive').disabled = false;

    var urls = p.preview_urls || {};
    var artUrl = previewAwakened ? (urls.awakened || urls.standing || '') : (urls.standing || urls.awakened || '');
    if (artUrl) {
      if (portraitFrame) portraitFrame.style.display = 'inline-flex';
      artImg.src = artUrl;
      artImg.style.display = 'block';
      placeholder.style.display = 'none';
    } else {
      if (portraitFrame) portraitFrame.style.display = 'none';
      artImg.style.display = 'none';
      placeholder.style.display = 'flex';
      $('placeholderName').textContent = p.name || p.id;
    }

    var iconUrl = urls.icon || artUrl;
    if (iconUrl) {
      diaImg.src = iconUrl;
      diaImg.style.display = 'block';
      diaFb.style.display = 'none';
    } else {
      diaImg.style.display = 'none';
      diaFb.style.display = 'inline';
      diaFb.textContent = (p.name || '✦').charAt(0).toUpperCase();
    }

    $('stagePartnerName').textContent = p.name || p.id;
    $('stageNativeId').textContent = '#' + (p.native_id || 10000);
    $('stagePartnerQuote').textContent = p.flavor_quote || p.title || p.description || '';

    var st = p.stats || {};
    $('statMiniFrag').textContent = Math.round(Number(st.frag != null ? st.frag : 50));
    $('statMiniStep').textContent = Math.round(Number(st.step != null ? st.step : 50));
    $('statMiniOver').textContent = Math.round(Number(st.over != null ? st.over : 50));

    var isSelected = p.id === appState.selected_partner_id;
    $('btnSelectPartner').textContent = isSelected ? '✓ 已选为当前搭档' : '设为当前搭档';

    // Render interactive hit-zone overlays tightly aligned to the standing-art frame
    zonesBox.innerHTML = '';
    var zones = (p.dynamic_art && p.dynamic_art.interaction && p.dynamic_art.interaction.hit_zones) || [];
    if (showHitZones && zones.length) {
      zones.forEach(function (z) {
        var zx = Number(z.x != null ? z.x : 0.25);
        var zy = Number(z.y != null ? z.y : 0.25);
        var zw = Number(z.w != null ? z.w : 0.35);
        var zh = Number(z.h != null ? z.h : 0.30);
        if (zw > 1.0) zw = 0.35;
        if (zh > 1.0) zh = 0.30;
        zx = Math.max(0, Math.min(0.95, zx));
        zy = Math.max(0, Math.min(0.95, zy));
        zw = Math.max(0.06, Math.min(1.0 - zx, zw));
        zh = Math.max(0.06, Math.min(1.0 - zy, zh));
        var box = document.createElement('div');
        box.className = 'hitzone-box';
        box.style.left = (zx * 100).toFixed(1) + '%';
        box.style.top = (zy * 100).toFixed(1) + '%';
        box.style.width = (zw * 100).toFixed(1) + '%';
        box.style.height = (zh * 100).toFixed(1) + '%';
        var tag = document.createElement('span');
        tag.className = 'hitzone-tag';
        tag.textContent = z.id || 'zone';
        box.appendChild(tag);
        box.onpointerdown = function (ev) { ev.stopPropagation(); };
        box.onclick = function (ev) {
          ev.stopPropagation();
          invoke('test_interaction', { partner_id: p.id, zone_id: z.id, scene_name: 'main_menu' }).then(function (r) {
            flashStageToast('触发热区 [' + z.id + '] · ' + (z.motion || 'motion') + ' / ' + (z.voice_group || 'voice'));
            setStatus(r && r.ok ? ('已触发互动热区: ' + z.id) : '互动已触发（可能处于冷却或开关未开启）');
          });
        };
        zonesBox.appendChild(box);
      });
    }
  }

  function renderProfileTab(p) {
    $('lblPartnerIdBadge').textContent = p.id + ' · native_id #' + (p.native_id || 0);
    $('inpName').value = p.name || '';
    $('inpTitle').value = p.title || '';
    $('selCharType').value = String(p.char_type || 0);
    $('chkAwakened').checked = !!p.awakened;
    $('inpQuote').value = p.flavor_quote || '';
    $('inpDesc').value = p.description || '';
    $('inpSkillDesc').value = p.skill_description || '';

    var st = p.stats || {};
    var frag = Math.round(Number(st.frag != null ? st.frag : 50));
    var step = Math.round(Number(st.step != null ? st.step : 50));
    var over = Math.round(Number(st.over != null ? st.over : 50));
    $('rngFrag').value = frag; $('valFrag').textContent = frag;
    $('rngStep').value = step; $('valStep').textContent = step;
    $('rngOver').value = over; $('valOver').textContent = over;

    var delBtn = $('btnDeletePartner');
    delBtn.textContent = (deleteArmedId === p.id) ? '再次点击确认删除' : '删除搭档';
  }

  function renderArtTab(p) {
    var a = p.assets || {};
    $('pathStanding').textContent = a.standing || '未设置';
    $('pathAwakened').textContent = a.awakened || '未设置';
    $('pathIcon').textContent = a.icon || '未设置';
    $('pathCutinImage').textContent = a.cutin_image || '未设置';
    $('pathCutinSfx').textContent = a.cutin_sfx || '未设置';
    if (a.icon_crop && !cropState.dragging) {
      cropState.cx = Number(a.icon_crop.cx != null ? a.icon_crop.cx : 0.5);
      cropState.cy = Number(a.icon_crop.cy != null ? a.icon_crop.cy : 0.35);
      cropState.zoom = Number(a.icon_crop.scale != null ? a.icon_crop.scale : 1.2);
      $('rngCropZoom').value = cropState.zoom;
      $('valCropZoom').textContent = cropState.zoom.toFixed(2) + '×';
    }
    drawCropper();
  }

  function renderTransformTab(p) {
    var tf = getPartnerTransform(p);
    $('rngTx').value = tf.offset_x; $('numTx').value = Math.round(tf.offset_x);
    $('rngTy').value = tf.offset_y; $('numTy').value = Math.round(tf.offset_y);
    $('rngTscale').value = tf.scale; $('numTscale').value = tf.scale.toFixed(2);
    $('rngTrot').value = tf.rotation; $('numTrot').value = Math.round(tf.rotation);
  }

  function renderDynamicTab(p) {
    var gt = appState.toggles || {};
    $('gtSpine').checked = gt.spine_enabled !== false;
    $('gtInteract').checked = gt.interaction_enabled !== false;
    $('gtVoice').checked = gt.voice_enabled !== false;
    $('gtLipSync').checked = gt.lip_sync_enabled !== false;
    $('gtCatalog').checked = gt.native_catalog_enabled !== false;

    var da = p.dynamic_art || {};
    var sp = da.spine || {};
    var anims = sp.animations || {};
    var inter = da.interaction || {};

    $('ptDynamicEnabled').checked = !!da.enabled;
    $('ptTouchEnabled').checked = inter.touch_enabled !== false;
    $('ptVoiceEnabled').checked = inter.voice_enabled !== false;
    $('ptLipSync').checked = sp.lip_sync !== false;

    if ($('chkGameStartVoice')) $('chkGameStartVoice').checked = inter.game_start_voice_enabled !== false;

    $('pathSpineModel').textContent = sp.model || '未设置';
    $('pathSpineAtlas').textContent = sp.atlas || '未设置';
    $('pathSpineTex').textContent = (sp.model && sp.atlas) ? '已关联 Spine 目录贴图（可追加导入多张 .png）' : '未设置';

    $('inpAnimIdle').value = anims.idle || 'idle';
    $('inpAnimGreeting').value = anims.greeting || 'greeting';
    $('inpAnimSelect').value = anims.select || 'select';
    $('inpAnimClear').value = anims.result_clear || 'result_clear';
    $('inpAnimFail').value = anims.result_fail || 'result_fail';
    $('inpSpineSkin').value = sp.skin || '';

    // Hit-Zone editor list
    var zList = $('hitZonesList');
    zList.innerHTML = '';
    var zones = inter.hit_zones || [];
    if (!zones.length) {
      var emp = document.createElement('div');
      emp.className = 'muted-xs';
      emp.textContent = '暂无热区，点击「+ 添加热区」创建头部/身体互动区域';
      zList.appendChild(emp);
    } else {
      zones.forEach(function (z, idx) {
        var row = document.createElement('div');
        row.className = 'zone-item';

        var top = document.createElement('div');
        top.className = 'zone-row';
        var title = document.createElement('strong');
        title.textContent = '热区 #' + (idx + 1) + ' · ' + (z.id || 'zone');
        var btns = document.createElement('div');
        btns.style.display = 'flex';
        btns.style.gap = '5px';

        var testBtn = document.createElement('button');
        testBtn.className = 'btn btn-secondary btn-sm';
        testBtn.textContent = '测试触发';
        testBtn.onclick = function () {
          invoke('test_interaction', { partner_id: p.id, zone_id: z.id, scene_name: 'main_menu' }).then(function () {
            flashStageToast('测试热区: ' + z.id);
          });
        };

        var rmBtn = document.createElement('button');
        rmBtn.className = 'btn btn-ghost btn-sm';
        rmBtn.textContent = '移除';
        rmBtn.onclick = function () {
          var next = zones.slice();
          next.splice(idx, 1);
          saveHitZones(p, next);
        };
        btns.appendChild(testBtn);
        btns.appendChild(rmBtn);
        top.appendChild(title);
        top.appendChild(btns);

        var grid = document.createElement('div');
        grid.className = 'zone-inputs';
        function makeInp(lbl, val, field, isNum) {
          var wrap = document.createElement('label');
          wrap.className = 'field';
          var spn = document.createElement('span');
          spn.textContent = lbl;
          var inp = document.createElement('input');
          inp.className = 'input compact';
          inp.type = isNum ? 'number' : 'text';
          if (isNum) inp.step = (field === 'cooldown_ms') ? '100' : '0.02';
          inp.value = val;
          inp.onchange = function () {
            var next = zones.map(function (it) { return Object.assign({}, it); });
            next[idx][field] = isNum ? Number(inp.value) : inp.value;
            saveHitZones(p, next);
          };
          wrap.appendChild(spn);
          wrap.appendChild(inp);
          return wrap;
        }
        grid.appendChild(makeInp('ID', z.id || '', 'id', false));
        grid.appendChild(makeInp('动作 Motion', z.motion || '', 'motion', false));
        grid.appendChild(makeInp('语音组', z.voice_group || 'tap', 'voice_group', false));
        grid.appendChild(makeInp('冷却 ms', z.cooldown_ms || 900, 'cooldown_ms', true));
        grid.appendChild(makeInp('X (0-1)', z.x != null ? z.x : 0.3, 'x', true));
        grid.appendChild(makeInp('Y (0-1)', z.y != null ? z.y : 0.1, 'y', true));
        grid.appendChild(makeInp('W (0-1)', z.w != null ? z.w : 0.4, 'w', true));
        grid.appendChild(makeInp('H (0-1)', z.h != null ? z.h : 0.3, 'h', true));

        row.appendChild(top);
        row.appendChild(grid);
        zList.appendChild(row);
      });
    }

    // Voice pool list
    var vList = $('voiceGroupsList');
    vList.innerHTML = '';
    var voices = p.voices || {};
    VOICE_GROUPS.forEach(function (vg) {
      var clips = voices[vg.key] || [];
      var item = document.createElement('div');
      item.className = 'voice-item';

      var info = document.createElement('div');
      var nm = document.createElement('div');
      nm.className = 'asset-title';
      nm.textContent = vg.label;
      var cnt = document.createElement('div');
      cnt.className = 'muted-xs';
      if (clips.length) {
        var names = clips.map(function (c) { return String(c).split('/').pop(); }).slice(0, 2).join(', ');
        cnt.textContent = '已导入 ' + clips.length + ' 条 · ' + names + (clips.length > 2 ? ' …' : '');
      } else {
        cnt.textContent = '未导入语音片段';
      }
      info.appendChild(nm);
      info.appendChild(cnt);

      var acts = document.createElement('div');
      acts.className = 'voice-actions';
      var playBtn = document.createElement('button');
      playBtn.className = 'btn btn-ghost btn-sm';
      playBtn.textContent = '试听';
      playBtn.disabled = !clips.length;
      playBtn.onclick = function () {
        invoke('test_voice', { partner_id: p.id, voice_group: vg.key }).then(function (r) {
          setStatus(r && r.ok ? ('正在试听语音组: ' + vg.key) : '无法播放语音（请检查全局/角色语音开关）');
        });
      };

      var pickBtn = document.createElement('button');
      pickBtn.className = 'btn btn-secondary btn-sm';
      pickBtn.textContent = '+ 导入语音';
      pickBtn.onclick = function () {
        pickAssetForSlot(p.id, 'voice:' + vg.key);
      };

      acts.appendChild(playBtn);
      if (clips.length) {
        var clrBtn = document.createElement('button');
        clrBtn.className = 'btn btn-ghost btn-sm';
        clrBtn.textContent = '清空';
        clrBtn.onclick = function () {
          var vPatch = {};
          vPatch[vg.key] = [];
          invoke('update_partner', { partner_id: p.id, patch: { voices: vPatch } }).then(function () {
            setStatus('已清空语音组: ' + vg.key);
            refreshState(true);
          });
        };
        acts.appendChild(clrBtn);
      }
      acts.appendChild(pickBtn);
      item.appendChild(info);
      item.appendChild(acts);
      vList.appendChild(item);
    });
  }

  function consentBadgeInfo(st) {
    if (!st || !st.installed) return { cls: 'b-err', text: '未安装' };
    if (st.quarantined) return { cls: 'b-err', text: '已隔离' };
    if (st.awaiting_consent) return { cls: 'b-warn', text: '待 Manager 授权' };
    if (!st.enabled) return { cls: 'b-off', text: '未启用' };
    return { cls: 'b-ok', text: '已就绪' };
  }

  function renderSkillsTab(p) {
    var listEl = $('skillsList');
    listEl.innerHTML = '';

    var bindings = p.skill_bindings || p.skills || [];
    var discovered = appState.skills || [];
    var merged = [];
    var seen = {};

    discovered.forEach(function (sk) {
      var bound = bindings.find(function (b) { return b.skill_id === sk.id; });
      seen[sk.id] = true;
      merged.push({
        skill_id: sk.id,
        mod_id: sk.owner_mod_id || (bound && bound.mod_id) || '',
        name: sk.name || sk.id,
        description: sk.description || '',
        requires_offline: sk.requires_offline !== false,
        config_schema: sk.config_schema || null,
        mod_status: sk.mod_status || (bound && bound.mod_status) || null,
        bound: !!bound,
        enabled: bound ? (bound.enabled !== false) : false,
        config: (bound && bound.config && typeof bound.config === 'object') ? Object.assign({}, bound.config) : {}
      });
    });

    bindings.forEach(function (b) {
      if (seen[b.skill_id]) return;
      merged.push({
        skill_id: b.skill_id,
        mod_id: b.mod_id || '',
        name: b.skill_id,
        description: '该搭档引用了此外部技能，但当前会话未加载其注册表（可能未安装、未启用或等待授权）。',
        requires_offline: true,
        config_schema: null,
        mod_status: b.mod_status || null,
        bound: true,
        enabled: b.enabled !== false,
        config: (b.config && typeof b.config === 'object') ? Object.assign({}, b.config) : {}
      });
    });

    if (!merged.length) {
      var emp = document.createElement('div');
      emp.className = 'card';
      emp.innerHTML = '<div class="muted-xs">当前未发现已安装的外部搭档技能 Mod。你可以安装 <code>ark.partner_skill_demo</code> 或任意 Manifest v2 技能 Mod 后在 Mod Manager 启用。</div>';
      listEl.appendChild(emp);
      return;
    }

    merged.forEach(function (entry) {
      var card = document.createElement('div');
      card.className = 'skill-card';

      var head = document.createElement('div');
      head.className = 'skill-head';
      var left = document.createElement('div');
      var title = document.createElement('div');
      title.className = 'skill-title';
      title.textContent = entry.name;
      var meta = document.createElement('div');
      meta.className = 'skill-meta';
      meta.textContent = entry.skill_id + (entry.mod_id ? (' · Mod: ' + entry.mod_id) : '');
      left.appendChild(title);
      left.appendChild(meta);

      var badges = document.createElement('div');
      badges.style.display = 'flex';
      badges.style.gap = '5px';
      if (entry.mod_id) {
        var bInfo = consentBadgeInfo(entry.mod_status);
        var bSt = document.createElement('span');
        bSt.className = 'badge ' + bInfo.cls;
        bSt.textContent = bInfo.text;
        badges.appendChild(bSt);
      }
      if (entry.requires_offline) {
        var bOff = document.createElement('span');
        bOff.className = 'badge b-info';
        bOff.textContent = '仅离线';
        badges.appendChild(bOff);
      }

      head.appendChild(left);
      head.appendChild(badges);
      card.appendChild(head);

      if (entry.description) {
        var desc = document.createElement('div');
        desc.className = 'skill-desc';
        desc.textContent = entry.description;
        card.appendChild(desc);
      }

      // Dynamic config_schema form
      var draftCfg = Object.assign({}, entry.config);
      var props = (entry.config_schema && entry.config_schema.properties) || null;
      if (props && Object.keys(props).length > 0) {
        var form = document.createElement('div');
        form.className = 'skill-config-form';
        Object.keys(props).forEach(function (k) {
          var prop = props[k] || {};
          var curVal = draftCfg[k] !== undefined ? draftCfg[k] : prop.default;
          var field = document.createElement('label');
          field.className = 'field';
          if (prop.type === 'boolean') {
            field.className = 'field check-inline';
            var chk = document.createElement('input');
            chk.type = 'checkbox';
            chk.checked = !!curVal;
            chk.onchange = function () { draftCfg[k] = chk.checked; };
            var lbl = document.createElement('span');
            lbl.textContent = prop.title || k;
            field.appendChild(chk);
            field.appendChild(lbl);
          } else if (Array.isArray(prop.enum) && prop.enum.length > 0) {
            var lblSel = document.createElement('span');
            lblSel.textContent = prop.title || k;
            var sel = document.createElement('select');
            sel.className = 'input compact';
            prop.enum.forEach(function (opt) {
              var o = document.createElement('option');
              o.value = String(opt);
              o.textContent = String(opt);
              if (String(opt) === String(curVal)) o.selected = true;
              sel.appendChild(o);
            });
            sel.onchange = function () { draftCfg[k] = sel.value; };
            field.appendChild(lblSel);
            field.appendChild(sel);
          } else if (prop.type === 'integer' || prop.type === 'number') {
            var lblN = document.createElement('span');
            lblN.textContent = prop.title || k;
            var inpN = document.createElement('input');
            inpN.type = 'number';
            inpN.className = 'input compact';
            if (prop.minimum != null) inpN.min = prop.minimum;
            if (prop.maximum != null) inpN.max = prop.maximum;
            if (prop.step != null) inpN.step = prop.step;
            inpN.value = curVal != null ? curVal : 0;
            inpN.onchange = function () {
              draftCfg[k] = (prop.type === 'integer') ? Math.round(Number(inpN.value)) : Number(inpN.value);
            };
            field.appendChild(lblN);
            field.appendChild(inpN);
          } else {
            var lblS = document.createElement('span');
            lblS.textContent = prop.title || k;
            var inpS = document.createElement('input');
            inpS.type = 'text';
            inpS.className = 'input compact';
            inpS.value = curVal != null ? String(curVal) : '';
            inpS.onchange = function () { draftCfg[k] = inpS.value; };
            field.appendChild(lblS);
            field.appendChild(inpS);
          }
          form.appendChild(field);
        });
        card.appendChild(form);
      }

      var foot = document.createElement('div');
      foot.className = 'skill-foot';

      var toggleLabel = document.createElement('label');
      toggleLabel.className = 'switch-item';
      var tog = document.createElement('input');
      tog.type = 'checkbox';
      tog.checked = entry.bound && entry.enabled;
      tog.onchange = function () {
        invoke('set_skill_binding', {
          partner_id: p.id,
          mod_id: entry.mod_id,
          skill_id: entry.skill_id,
          enabled: tog.checked,
          config: draftCfg
        }).then(function () {
          setStatus((tog.checked ? '已启用技能: ' : '已关闭技能: ') + entry.name);
          refreshState(true);
        }).catch(function (e) { setStatus(String(e && e.message || e), true); });
      };
      var togText = document.createElement('span');
      togText.textContent = (entry.bound && entry.enabled) ? '已绑定并启用' : '启用此技能';
      toggleLabel.appendChild(tog);
      toggleLabel.appendChild(togText);

      var rightBtns = document.createElement('div');
      rightBtns.style.display = 'flex';
      rightBtns.style.gap = '6px';

      if (props && Object.keys(props).length > 0) {
        var saveCfgBtn = document.createElement('button');
        saveCfgBtn.className = 'btn btn-primary btn-sm';
        saveCfgBtn.textContent = '保存参数';
        saveCfgBtn.onclick = function () {
          invoke('set_skill_binding', {
            partner_id: p.id,
            mod_id: entry.mod_id,
            skill_id: entry.skill_id,
            enabled: tog.checked,
            config: draftCfg
          }).then(function () {
            setStatus('已保存技能配置参数: ' + entry.name);
            refreshState(true);
          }).catch(function (e) { setStatus(String(e && e.message || e), true); });
        };
        rightBtns.appendChild(saveCfgBtn);
      }

      if (entry.mod_id) {
        var mgrBtn = document.createElement('button');
        mgrBtn.className = 'btn btn-secondary btn-sm';
        mgrBtn.textContent = (entry.mod_status && entry.mod_status.awaiting_consent)
          ? '前往 Manager 授权'
          : '在 Manager 管理';
        mgrBtn.onclick = function () {
          invoke('request_manager_consent', { mod_id: entry.mod_id, close_studio: true }).then(function () {
            setStatus('已请求 Mod Manager 打开 ' + entry.mod_id + ' 详情页');
          }).catch(function (e) { setStatus(String(e && e.message || e), true); });
        };
        rightBtns.appendChild(mgrBtn);
      }

      foot.appendChild(toggleLabel);
      foot.appendChild(rightBtns);
      card.appendChild(foot);
      listEl.appendChild(card);
    });
  }

  function renderCalibrationHud() {
    var calHud = $('calibrationHud');
    var calCanvas = $('calGestureCanvas');
    var shell = $('studioShell');
    if (!appState.drag_mode) {
      document.body.classList.remove('calibration-mode');
      calHud.style.display = 'none';
      if (calCanvas) calCanvas.style.display = 'none';
      shell.style.display = 'flex';
      return;
    }
    document.body.classList.add('calibration-mode');
    shell.style.display = 'none';
    calHud.style.display = 'flex';
    if (calCanvas) calCanvas.style.display = 'block';

    var pid = appState.drag_partner_id || activePartnerId;
    var p = (appState.partners || []).find(function (x) { return x.id === pid; }) || getActivePartner();
    $('calTitle').textContent = '主菜单立绘调整 · ' + (p ? (p.name || p.id) : pid);
    $('calHint').textContent = '实时同步为默认全局偏移';

    var tf = getPartnerTransform(p);
    $('calX').value = Math.round(tf.offset_x);
    $('calY').value = Math.round(tf.offset_y);
    $('calScale').value = tf.scale.toFixed(2);
    $('calRot').value = Math.round(tf.rotation);
  }

  function renderAll() {
    renderCalibrationHud();
    if (appState.drag_mode) return;

    renderHeader();
    renderPartnerRail();
    var p = getActivePartner();
    renderStage(p);

    var hasPartner = !!p;
    $('emptyWorkbench').style.display = hasPartner ? 'none' : 'flex';
    $('workbenchPanels').style.display = hasPartner ? 'block' : 'none';
    if (!p) return;

    renderProfileTab(p);
    renderArtTab(p);
    renderTransformTab(p);
    renderDynamicTab(p);
    renderSkillsTab(p);
  }

  // ==================== Interactive Diamond Icon Cropper ====================
  function loadCropperImage(url) {
    if (!url) {
      cropState.img = null;
      cropState.imgUrl = '';
      drawCropper();
      return;
    }
    if (cropState.imgUrl === url && cropState.img) {
      drawCropper();
      return;
    }
    var img = new Image();
    img.onload = function () {
      cropState.img = img;
      cropState.imgUrl = url;
      drawCropper();
    };
    img.onerror = function () {
      cropState.img = null;
      cropState.imgUrl = '';
      drawCropper();
    };
    img.src = url;
  }

  function loadCropperImageFromPartner(p) {
    if (!p) return;
    var urls = p.preview_urls || {};
    var url = '';
    if (cropState.source === 'awakened') url = urls.awakened || urls.standing || '';
    else if (cropState.source === 'custom') url = urls.crop_source || urls.standing || '';
    else url = urls.standing || urls.awakened || '';
    loadCropperImage(url);
  }

  function drawDiamondPath(ctx, cx, cy, halfDiag) {
    ctx.beginPath();
    ctx.moveTo(cx, cy - halfDiag);
    ctx.lineTo(cx + halfDiag, cy);
    ctx.lineTo(cx, cy + halfDiag);
    ctx.lineTo(cx - halfDiag, cy);
    ctx.closePath();
  }

  function drawCroppedImageOnto(ctx, size, withOverlayMask, withBorder) {
    ctx.clearRect(0, 0, size, size);
    var img = cropState.img;
    if (img && img.naturalWidth > 0 && img.naturalHeight > 0) {
      var baseScale = Math.max(size / img.naturalWidth, size / img.naturalHeight);
      var effScale = baseScale * cropState.zoom;
      var drawW = img.naturalWidth * effScale;
      var drawH = img.naturalHeight * effScale;
      var dx = size * 0.5 - cropState.cx * drawW;
      var dy = size * 0.5 - cropState.cy * drawH;

      if (!withOverlayMask) {
        ctx.save();
        drawDiamondPath(ctx, size * 0.5, size * 0.5, size * 0.485);
        ctx.clip();
        ctx.drawImage(img, dx, dy, drawW, drawH);
        ctx.restore();
      } else {
        ctx.drawImage(img, dx, dy, drawW, drawH);
      }
    } else {
      ctx.fillStyle = '#32234a';
      if (!withOverlayMask) {
        ctx.save();
        drawDiamondPath(ctx, size * 0.5, size * 0.5, size * 0.485);
        ctx.clip();
        ctx.fillRect(0, 0, size, size);
        ctx.restore();
      } else {
        ctx.fillRect(0, 0, size, size);
      }
      ctx.fillStyle = '#c8b6da';
      ctx.font = 'bold ' + Math.round(size * 0.065) + 'px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('请先导入立绘或图片', size * 0.5, size * 0.52);
    }

    if (withOverlayMask) {
      // Dim exterior outside the Arcaea diamond cutout
      ctx.save();
      ctx.fillStyle = 'rgba(20, 12, 34, 0.58)';
      ctx.beginPath();
      ctx.rect(0, 0, size, size);
      var r = size * 0.44;
      ctx.moveTo(size * 0.5, size * 0.5 - r);
      ctx.lineTo(size * 0.5 - r, size * 0.5);
      ctx.lineTo(size * 0.5, size * 0.5 + r);
      ctx.lineTo(size * 0.5 + r, size * 0.5);
      ctx.closePath();
      ctx.fill('evenodd');
      ctx.restore();

      ctx.save();
      drawDiamondPath(ctx, size * 0.5, size * 0.5, size * 0.44);
      ctx.strokeStyle = 'rgba(244, 232, 255, 0.92)';
      ctx.lineWidth = 2;
      ctx.stroke();
      ctx.restore();
    } else if (withBorder) {
      ctx.save();
      drawDiamondPath(ctx, size * 0.5, size * 0.5, size * 0.478);
      ctx.strokeStyle = 'rgba(246, 238, 255, 0.92)';
      ctx.lineWidth = Math.max(2, size * 0.022);
      ctx.stroke();
      ctx.restore();
    }
  }

  function drawCropper() {
    var mainCanvas = $('cropCanvas');
    var prevCanvas = $('cropPreviewCanvas');
    if (mainCanvas) drawCroppedImageOnto(mainCanvas.getContext('2d'), mainCanvas.width, true, false);
    if (prevCanvas) drawCroppedImageOnto(prevCanvas.getContext('2d'), prevCanvas.width, false, cropState.border);
  }

  function exportCroppedDiamondPng() {
    var off = document.createElement('canvas');
    off.width = 256;
    off.height = 256;
    drawCroppedImageOnto(off.getContext('2d'), 256, false, cropState.border);
    return off.toDataURL('image/png');
  }

  // ==================== Actions ====================
  function pickAssetForSlot(partnerId, slot) {
    setStatus('正在打开系统文件选择器...');
    invoke('pick_and_set_asset', { partner_id: partnerId, slot: slot }).then(function (res) {
      if (slot === 'crop_source') {
        cropState.source = 'custom';
        updateCropSourceChips();
        if (res && res.preview_url) loadCropperImage(res.preview_url);
        setStatus('已加载独立裁切源图片');
        return;
      }
      setStatus('已导入资源到槽位: ' + slot);
      refreshState(true).then(function () {
        var p = getActivePartner();
        if (p && (slot === 'standing' || slot === 'awakened')) loadCropperImageFromPartner(p);
      });
    }).catch(function (e) {
      var msg = String(e && e.message || e);
      if (msg !== 'cancelled') setStatus('导入失败: ' + msg, true);
      else setStatus('已取消文件选择');
    });
  }

  function saveHitZones(p, nextZones) {
    invoke('update_partner', {
      partner_id: p.id,
      patch: { dynamic_art: { interaction: { hit_zones: nextZones } } }
    }).then(function () {
      setStatus('已更新触摸热区');
      refreshState(true);
    }).catch(function (e) { setStatus(String(e && e.message || e), true); });
  }

  function pushTransformLive(p, tf, persist) {
    if (!p) return;
    p.transforms = p.transforms || {};
    var clean = { x: tf.offset_x, y: tf.offset_y, scale: tf.scale, rotation: tf.rotation };
    p.transforms['default'] = clean;
    if (persist) {
      ['main_menu', 'partner_select', 'result'].forEach(function (sk) {
        p.transforms[sk] = Object.assign({}, clean);
      });
    }
    var method = persist ? 'set_transform' : 'preview_transform';
    invoke(method, {
      partner_id: p.id,
      scene_key: 'default',
      apply_all: true,
      offset_x: tf.offset_x,
      offset_y: tf.offset_y,
      scale: tf.scale,
      rotation: tf.rotation
    }).then(function () {
      if (persist) setStatus('已保存全局默认偏移与缩放');
    }).catch(function (e) {
      if (persist) setStatus(String(e && e.message || e), true);
    });
  }

  function updateCropSourceChips() {
    $('btnCropFromStanding').classList.toggle('active', cropState.source === 'standing');
    $('btnCropFromAwakened').classList.toggle('active', cropState.source === 'awakened');
    $('btnCropImportImage').classList.toggle('active', cropState.source === 'custom');
  }

  // ==================== Event Wiring ====================
  function bindEvents() {
    // Top bar
    $('btnClose').onclick = function () { getBridge().close('user_close'); };
    $('btnTheme').onclick = function () {
      var next = appState.theme === 'dark' ? 'light' : 'dark';
      applyTheme(next);
      invoke('set_theme', { theme: next });
    };

    // Create modal
    function openCreateModal() {
      $('newName').value = '';
      $('newTitle').value = '';
      $('newQuote').value = '';
      $('newId').value = '';
      $('createModal').style.display = 'flex';
      $('newName').focus();
    }
    $('btnNewPartner').onclick = openCreateModal;
    $('btnEmptyCreate').onclick = openCreateModal;
    $('btnCloseCreate').onclick = function () { $('createModal').style.display = 'none'; };
    $('btnCancelCreate').onclick = function () { $('createModal').style.display = 'none'; };
    $('btnConfirmCreate').onclick = function () {
      var name = ($('newName').value || '').trim();
      if (!name) { setStatus('请填写角色名称', true); return; }
      var spec = {
        name: name,
        title: ($('newTitle').value || '').trim(),
        flavor_quote: ($('newQuote').value || '').trim()
      };
      var customId = ($('newId').value || '').trim();
      if (customId) spec.id = customId;
      invoke('create_partner', { partner: spec }).then(function (res) {
        $('createModal').style.display = 'none';
        if (res && res.id) activePartnerId = res.id;
        setStatus('已创建搭档: ' + name);
        refreshState(true);
      }).catch(function (e) { setStatus('创建失败: ' + String(e && e.message || e), true); });
    };

    // Import / Export modals
    function openImportModal() {
      $('importReportBox').style.display = 'none';
      $('importModal').style.display = 'flex';
    }
    $('btnImportArchive').onclick = openImportModal;
    $('btnEmptyImport').onclick = openImportModal;
    $('btnCloseImport').onclick = function () { $('importModal').style.display = 'none'; };
    $('btnCancelImport').onclick = function () { $('importModal').style.display = 'none'; };
    $('btnPickImportZip').onclick = function () {
      var policy = $('selConflictPolicy').value || 'rename';
      setStatus('正在选择 .arkpartner.zip...');
      invoke('import_partner', { conflict_policy: policy }).then(function (res) {
        var rpt = (res && res.report) || {};
        if (rpt.partner_id) activePartnerId = rpt.partner_id;
        var box = $('importReportBox');
        box.innerHTML = '';
        var head = document.createElement('div');
        head.innerHTML = '<strong>导入成功：</strong>' + (rpt.partner_id || '') + ' (native_id #' + (rpt.native_id || 0) + ') · 校验文件数: ' + (rpt.file_count || rpt.imported_files || 0);
        box.appendChild(head);

        var deps = rpt.skill_mod_statuses || rpt.skill_dependencies || [];
        if (deps.length) {
          var sub = document.createElement('div');
          sub.className = 'muted-xs';
          sub.textContent = '外部技能依赖检查：';
          box.appendChild(sub);
          deps.forEach(function (d) {
            var dr = document.createElement('div');
            dr.className = 'dep-row';
            var info = document.createElement('span');
            var stLabel = !d.installed ? '未安装' : (d.awaiting_consent ? '待 Manager 授权' : (d.enabled ? '已就绪' : '已禁用'));
            info.textContent = (d.mod_id || d.skill_id) + ' · ' + stLabel;
            dr.appendChild(info);
            if (d.mod_id && (!d.installed || d.awaiting_consent || !d.enabled)) {
              var btn = document.createElement('button');
              btn.className = 'btn btn-secondary btn-sm';
              btn.textContent = '前往 Manager';
              btn.onclick = function () {
                invoke('request_manager_consent', { mod_id: d.mod_id, close_studio: true });
              };
              dr.appendChild(btn);
            }
            box.appendChild(dr);
          });
        }
        box.style.display = 'flex';
        setStatus('已导入搭档包: ' + (rpt.partner_id || ''));
        refreshState(true);
      }).catch(function (e) {
        var msg = String(e && e.message || e);
        if (msg !== 'cancelled') setStatus('导入失败: ' + msg, true);
      });
    };

    $('btnExportArchive').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      setStatus('正在打包纯数据 .arkpartner.zip...');
      invoke('export_partner', { partner_id: p.id, prompt_os_export: true }).then(function (res) {
        var path = (res && (res.exported_path || res.local_path)) || '';
        setStatus('导出完成: ' + path);
      }).catch(function (e) { setStatus('导出失败: ' + String(e && e.message || e), true); });
    };

    // Workbench tabs
    document.querySelectorAll('#workbenchTabs .tab-btn').forEach(function (btn) {
      btn.onclick = function () {
        activeTab = btn.getAttribute('data-tab') || 'profile';
        document.querySelectorAll('#workbenchTabs .tab-btn').forEach(function (b) {
          b.classList.toggle('active', b === btn);
        });
        document.querySelectorAll('.tab-panel').forEach(function (pn) {
          pn.classList.toggle('active', pn.getAttribute('data-panel') === activeTab);
        });
        if (activeTab === 'art') loadCropperImageFromPartner(getActivePartner());
      };
    });

    // Portrait preview toggles
    $('chkPreviewAwakened').onchange = function (e) { previewAwakened = e.target.checked; renderStage(getActivePartner()); };
    $('chkShowHitZones').onchange = function (e) { showHitZones = e.target.checked; renderStage(getActivePartner()); };

    // Select active custom partner
    $('btnSelectPartner').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      invoke('select_partner', { partner_id: p.id }).then(function () {
        setStatus('已切换当前搭档为: ' + (p.name || p.id));
        refreshState(true);
      }).catch(function (e) { setStatus(String(e && e.message || e), true); });
    };

    // Enter Native MainMenu Drag Calibration (global default offset)
    function triggerNativeDrag() {
      var p = getActivePartner();
      if (!p) return;
      var ensureSelected = (appState.selected_partner_id !== p.id && appState.injection_allowed)
        ? invoke('select_partner', { partner_id: p.id }).then(function () {
            appState.selected_partner_id = p.id;
          })
        : Promise.resolve();
      ensureSelected.then(function () {
        return invoke('enter_native_drag_mode', { partner_id: p.id, scene_key: 'default' });
      }).catch(function (e) {
        setStatus('无法进入主菜单调整: ' + String(e && e.message || e), true);
      });
    }
    $('btnEnterNativeDrag').onclick = triggerNativeDrag;
    $('btnTabEnterNativeDrag').onclick = triggerNativeDrag;

    // Calibration HUD controls + transparent fullscreen gestures directly over MainMenuScene
    function readCalTransform() {
      return {
        offset_x: Number($('calX').value || 0),
        offset_y: Number($('calY').value || 0),
        scale: Math.max(0.2, Math.min(4.0, Number($('calScale').value || 1))),
        rotation: Number($('calRot').value || 0)
      };
    }
    function applyCalUpdate(tf, pushNative) {
      var pid = appState.drag_partner_id || activePartnerId;
      var p = (appState.partners || []).find(function (x) { return x.id === pid; }) || getActivePartner();
      if (p) {
        p.transforms = p.transforms || {};
        p.transforms['default'] = { x: tf.offset_x, y: tf.offset_y, scale: tf.scale, rotation: tf.rotation };
      }
      $('calX').value = Math.round(tf.offset_x);
      $('calY').value = Math.round(tf.offset_y);
      $('calScale').value = tf.scale.toFixed(2);
      $('calRot').value = Math.round(tf.rotation);
      if (pushNative && pid) {
        invoke('preview_transform', Object.assign({ partner_id: pid, scene_key: 'default' }, tf));
      }
    }
    ['calX', 'calY', 'calScale', 'calRot'].forEach(function (id) {
      $(id).oninput = function () {
        applyCalUpdate(readCalTransform(), true);
      };
    });
    $('calReset').onclick = function () {
      applyCalUpdate({ offset_x: 0, offset_y: 0, scale: 1, rotation: 0 }, true);
    };
    $('calCancel').onclick = function () {
      invoke('exit_native_drag_mode', { commit: false });
    };
    $('calCommit').onclick = function () {
      var pid = appState.drag_partner_id || activePartnerId;
      var tf = readCalTransform();
      invoke('preview_transform', Object.assign({ partner_id: pid, scene_key: 'default' }, tf))
        .then(function (result) {
          if (!result || !result.ok) throw new Error('无法应用位置参数');
          return invoke('set_transform', Object.assign({ partner_id: pid, scene_key: 'default', apply_all: true }, tf))
            .then(function () { return invoke('exit_native_drag_mode', { commit: true }); });
        }).catch(function (e) { $('calHint').textContent = String(e.message || e); });
    };

    var calCanvas = $('calGestureCanvas');
    if (calCanvas) {
      var calPointers = {};
      var calDrag = { active: false, startX: 0, startY: 0, baseX: 0, baseY: 0 };
      var calPinch = null;
      var calLastSend = 0;

      function calPtrList() {
        return Object.keys(calPointers).map(function (k) { return calPointers[k]; });
      }
      function startCalPinch() {
        var pts = calPtrList();
        if (pts.length < 2) return;
        var tf = readCalTransform();
        calPinch = {
          dist: Math.max(10, Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y)),
          midX: (pts[0].x + pts[1].x) * 0.5,
          midY: (pts[0].y + pts[1].y) * 0.5,
          baseScale: tf.scale,
          baseX: tf.offset_x,
          baseY: tf.offset_y
        };
        calDrag.active = false;
      }
      calCanvas.onpointerdown = function (e) {
        calPointers[e.pointerId] = { x: e.clientX, y: e.clientY };
        if (calCanvas.setPointerCapture) {
          try { calCanvas.setPointerCapture(e.pointerId); } catch (_) {}
        }
        if (Object.keys(calPointers).length >= 2) {
          startCalPinch();
        } else {
          var tf = readCalTransform();
          calDrag = { active: true, startX: e.clientX, startY: e.clientY, baseX: tf.offset_x, baseY: tf.offset_y };
          calPinch = null;
        }
      };
      calCanvas.onpointermove = function (e) {
        if (!calPointers[e.pointerId]) return;
        calPointers[e.pointerId] = { x: e.clientX, y: e.clientY };
        var pts = calPtrList();
        var now = Date.now();
        var shouldSend = (now - calLastSend) >= 16;
        var unit = calDesignScale();
        if (pts.length >= 2) {
          if (!calPinch) startCalPinch();
          var curDist = Math.max(10, Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y));
          var curMidX = (pts[0].x + pts[1].x) * 0.5;
          var curMidY = (pts[0].y + pts[1].y) * 0.5;
          var tf = readCalTransform();
          tf.scale = Math.max(0.2, Math.min(4.0, Number((calPinch.baseScale * (curDist / calPinch.dist)).toFixed(3))));
          tf.offset_x = Math.round(calPinch.baseX + (curMidX - calPinch.midX) / unit.x);
          tf.offset_y = Math.round(calPinch.baseY - (curMidY - calPinch.midY) / unit.y);
          if (shouldSend) calLastSend = now;
          applyCalUpdate(tf, shouldSend);
          return;
        }
        if (!calDrag.active) return;
        var tf2 = readCalTransform();
        tf2.offset_x = Math.round(calDrag.baseX + (e.clientX - calDrag.startX) / unit.x);
        tf2.offset_y = Math.round(calDrag.baseY - (e.clientY - calDrag.startY) / unit.y);
        if (shouldSend) calLastSend = now;
        applyCalUpdate(tf2, shouldSend);
      };
      function endCalPointer(e) {
        if (e && calPointers[e.pointerId]) delete calPointers[e.pointerId];
        var pts = calPtrList();
        if (pts.length === 1) {
          var tf = readCalTransform();
          calPinch = null;
          calDrag = { active: true, startX: pts[0].x, startY: pts[0].y, baseX: tf.offset_x, baseY: tf.offset_y };
          return;
        }
        calPinch = null;
        calDrag.active = false;
        applyCalUpdate(readCalTransform(), true);
      }
      calCanvas.onpointerup = endCalPointer;
      calCanvas.onpointercancel = endCalPointer;
    }

    // Profile tab controls
    ['Frag', 'Step', 'Over'].forEach(function (k) {
      $('rng' + k).oninput = function (e) { $('val' + k).textContent = e.target.value; };
    });
    $('btnSaveProfile').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      invoke('update_partner', {
        partner_id: p.id,
        patch: {
          name: $('inpName').value.trim() || p.id,
          title: $('inpTitle').value.trim(),
          char_type: Number($('selCharType').value || 0),
          awakened: $('chkAwakened').checked,
          flavor_quote: $('inpQuote').value.trim(),
          description: $('inpDesc').value.trim(),
          skill_description: $('inpSkillDesc').value.trim(),
          stats: {
            frag: Number($('rngFrag').value),
            step: Number($('rngStep').value),
            over: Number($('rngOver').value)
          }
        }
      }).then(function () {
        setStatus('已保存角色资料');
        refreshState(true);
      }).catch(function (e) { setStatus(String(e && e.message || e), true); });
    };
    $('btnDuplicatePartner').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      invoke('duplicate_partner', { partner_id: p.id, new_name: (p.name || p.id) + ' (Copy)' }).then(function (res) {
        if (res && res.id) activePartnerId = res.id;
        setStatus('已复制搭档');
        refreshState(true);
      }).catch(function (e) { setStatus(String(e && e.message || e), true); });
    };
    $('btnDeletePartner').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      if (deleteArmedId !== p.id) {
        deleteArmedId = p.id;
        $('btnDeletePartner').textContent = '再次点击确认删除';
        setStatus('再次点击「删除搭档」将永久移除该角色及本地资源');
        return;
      }
      deleteArmedId = '';
      invoke('delete_partner', { partner_id: p.id }).then(function () {
        activePartnerId = '';
        setStatus('已删除搭档: ' + p.id);
        refreshState(false);
      }).catch(function (e) { setStatus(String(e && e.message || e), true); });
    };

    // Art slot picker buttons
    document.querySelectorAll('[data-pick-slot]').forEach(function (btn) {
      btn.onclick = function () {
        var p = getActivePartner();
        if (!p) return;
        pickAssetForSlot(p.id, btn.getAttribute('data-pick-slot'));
      };
    });

    // Diamond Icon Cropper wiring
    $('btnCropFromStanding').onclick = function () {
      cropState.source = 'standing';
      updateCropSourceChips();
      loadCropperImageFromPartner(getActivePartner());
    };
    $('btnCropFromAwakened').onclick = function () {
      cropState.source = 'awakened';
      updateCropSourceChips();
      loadCropperImageFromPartner(getActivePartner());
    };
    $('btnCropImportImage').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      pickAssetForSlot(p.id, 'crop_source');
    };
    $('rngCropZoom').oninput = function (e) {
      cropState.zoom = Number(e.target.value || 1.2);
      $('valCropZoom').textContent = cropState.zoom.toFixed(2) + '×';
      drawCropper();
    };
    $('chkCropBorder').onchange = function (e) {
      cropState.border = e.target.checked;
      drawCropper();
    };
    $('btnCropReset').onclick = function () {
      cropState.cx = 0.5; cropState.cy = 0.35; cropState.zoom = 1.2;
      $('rngCropZoom').value = '1.2';
      $('valCropZoom').textContent = '1.20×';
      drawCropper();
    };
    var cropCanvas = $('cropCanvas');
    var cropPointers = {};
    var cropPinch = null;
    function cropPointerList() {
      return Object.keys(cropPointers).map(function (k) { return cropPointers[k]; });
    }
    cropCanvas.onpointerdown = function (e) {
      cropPointers[e.pointerId] = { x: e.clientX, y: e.clientY };
      if (cropCanvas.setPointerCapture) {
        try { cropCanvas.setPointerCapture(e.pointerId); } catch (_) {}
      }
      var pts = cropPointerList();
      if (pts.length >= 2) {
        cropPinch = {
          dist: Math.max(10, Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y)),
          baseZoom: cropState.zoom
        };
        cropState.dragging = false;
      } else {
        cropPinch = null;
        cropState.dragging = true;
        cropState.lastX = e.clientX;
        cropState.lastY = e.clientY;
      }
    };
    cropCanvas.onpointermove = function (e) {
      if (!cropPointers[e.pointerId] || !cropState.img) return;
      cropPointers[e.pointerId] = { x: e.clientX, y: e.clientY };
      var pts = cropPointerList();
      if (pts.length >= 2) {
        if (!cropPinch) {
          cropPinch = {
            dist: Math.max(10, Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y)),
            baseZoom: cropState.zoom
          };
        }
        var curDist = Math.max(10, Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y));
        cropState.zoom = Math.max(0.5, Math.min(4.0, Number((cropPinch.baseZoom * (curDist / cropPinch.dist)).toFixed(2))));
        $('rngCropZoom').value = cropState.zoom;
        $('valCropZoom').textContent = cropState.zoom.toFixed(2) + '×';
        drawCropper();
        return;
      }
      if (!cropState.dragging) return;
      var dx = e.clientX - cropState.lastX;
      var dy = e.clientY - cropState.lastY;
      cropState.lastX = e.clientX;
      cropState.lastY = e.clientY;
      var size = cropCanvas.width;
      var baseScale = Math.max(size / cropState.img.naturalWidth, size / cropState.img.naturalHeight);
      var drawW = cropState.img.naturalWidth * baseScale * cropState.zoom;
      var drawH = cropState.img.naturalHeight * baseScale * cropState.zoom;
      cropState.cx = Math.max(0.05, Math.min(0.95, cropState.cx - dx / Math.max(1, drawW)));
      cropState.cy = Math.max(0.05, Math.min(0.95, cropState.cy - dy / Math.max(1, drawH)));
      drawCropper();
    };
    function endCropPointer(e) {
      if (e && cropPointers[e.pointerId]) delete cropPointers[e.pointerId];
      var pts = cropPointerList();
      if (pts.length === 1) {
        cropPinch = null;
        cropState.dragging = true;
        cropState.lastX = pts[0].x;
        cropState.lastY = pts[0].y;
      } else {
        cropPinch = null;
        cropState.dragging = false;
      }
    }
    cropCanvas.onpointerup = endCropPointer;
    cropCanvas.onpointercancel = endCropPointer;
    $('btnCropSave').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      if (!cropState.img) return setStatus('请先选择并加载头像来源图片', true);
      var pngDataUrl;
      try { pngDataUrl = exportCroppedDiamondPng(); }
      catch (e) { return setStatus('无法导出头像图片 ' + String(e.message || e), true); }
      setStatus('正在保存 256×256 菱形头像...');
      invoke('save_cropped_icon', {
        partner_id: p.id,
        png_base64: pngDataUrl,
        crop: { source: cropState.source, cx: cropState.cx, cy: cropState.cy, scale: cropState.zoom }
      }).then(function () {
        setStatus('菱形头像已裁切并保存');
        refreshState(true);
      }).catch(function (e) { setStatus('保存头像失败: ' + String(e && e.message || e), true); });
    };

    // Global Transform tab wiring
    function readTransformTabSpec() {
      return {
        offset_x: Number($('numTx').value || 0),
        offset_y: Number($('numTy').value || 0),
        scale: Math.max(0.2, Math.min(4.0, Number($('numTscale').value || 1))),
        rotation: Number($('numTrot').value || 0)
      };
    }
    [
      ['rngTx', 'numTx'],
      ['rngTy', 'numTy'],
      ['rngTscale', 'numTscale'],
      ['rngTrot', 'numTrot']
    ].forEach(function (pair) {
      $(pair[0]).oninput = function () {
        $(pair[1]).value = $(pair[0]).value;
        pushTransformLive(getActivePartner(), readTransformTabSpec(), false);
      };
      $(pair[1]).oninput = function () {
        $(pair[0]).value = $(pair[1]).value;
        pushTransformLive(getActivePartner(), readTransformTabSpec(), false);
      };
    });
    $('btnSaveTransform').onclick = function () {
      pushTransformLive(getActivePartner(), readTransformTabSpec(), true);
    };
    $('btnResetTransform').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      invoke('reset_transform', { partner_id: p.id, scene_key: 'default', apply_all: true }).then(function () {
        setStatus('已恢复默认偏移与缩放');
        refreshState(true);
      });
    };

    // Global toggles & Dynamic Spine tab
    ['gtSpine', 'gtInteract', 'gtVoice', 'gtLipSync', 'gtCatalog'].forEach(function (id) {
      $(id).onchange = function () {
        invoke('set_global_toggles', {
          spine_enabled: $('gtSpine').checked,
          interaction_enabled: $('gtInteract').checked,
          voice_enabled: $('gtVoice').checked,
          lip_sync_enabled: $('gtLipSync').checked,
          native_catalog_enabled: $('gtCatalog').checked
        }).then(function () {
          setStatus('已更新全局开关');
          refreshState(true);
        });
      };
    });
    $('btnReloadCatalog').onclick = function () {
      invoke('reload_native_catalog', {}).then(function (r) {
        setStatus(r && r.ok ? '已重新挂载原生角色选择器表与资产' : '当前模式未启用原生角色注入（离线/社区服可用）');
        refreshState(true);
      });
    };
    $('btnSaveDynamic').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      invoke('update_partner', {
        partner_id: p.id,
        patch: {
          dynamic_art: {
            enabled: $('ptDynamicEnabled').checked,
            backend: 'spine',
            spine: {
              skin: $('inpSpineSkin').value.trim(),
              lip_sync: $('ptLipSync').checked,
              animations: {
                idle: $('inpAnimIdle').value.trim() || 'idle',
                greeting: $('inpAnimGreeting').value.trim() || 'greeting',
                select: $('inpAnimSelect').value.trim() || 'select',
                result_clear: $('inpAnimClear').value.trim() || 'result_clear',
                result_fail: $('inpAnimFail').value.trim() || 'result_fail'
              }
            },
            interaction: {
              touch_enabled: $('ptTouchEnabled').checked,
              voice_enabled: $('ptVoiceEnabled').checked,
              game_start_voice_enabled: $('chkGameStartVoice') ? $('chkGameStartVoice').checked : true
            }
          }
        }
      }).then(function () {
        setStatus('已保存 Spine 4.2 与互动配置');
        refreshState(true);
      }).catch(function (e) { setStatus(String(e && e.message || e), true); });
    };
    if ($('btnSaveVoicePolicy')) {
      $('btnSaveVoicePolicy').onclick = function () {
        var p = getActivePartner();
        if (!p) return;
        var gsEnabled = $('chkGameStartVoice').checked;
        invoke('update_partner', {
          partner_id: p.id,
          patch: {
            dynamic_art: {
              interaction: {
                game_start_voice_enabled: gsEnabled
              }
            }
          }
        }).then(function () {
          setStatus('已保存语音触发策略（开局技能横幅语音' + (gsEnabled ? '开启' : '关闭') + '）');
          refreshState(true);
        }).catch(function (e) { setStatus(String(e && e.message || e), true); });
      };
    }
    $('btnAddHitZone').onclick = function () {
      var p = getActivePartner();
      if (!p) return;
      var zones = ((p.dynamic_art && p.dynamic_art.interaction && p.dynamic_art.interaction.hit_zones) || []).slice();
      zones.push({
        id: 'zone_' + (zones.length + 1),
        x: 0.30, y: 0.25, w: 0.40, h: 0.28,
        motion: 'tap_01', voice_group: 'tap', cooldown_ms: 900
      });
      saveHitZones(p, zones);
    };
    $('btnStopVoice').onclick = function () {
      invoke('stop_voice', {}).then(function () { setStatus('已停止当前语音'); });
    };
  }

  // ==================== Boot ====================
  var booted = false;
  function boot() {
    if (booted) return;
    booted = true;
    bindEvents();
    var b = getBridge();
    if (window.arkWeb && !window.arkWeb.__previewMode && window.arkWeb.initialData) {
      appState = window.arkWeb.initialData;
      if (appState.selected_partner_id) activePartnerId = appState.selected_partner_id;
      applyTheme(appState.theme || 'light');
      renderAll();
      loadCropperImageFromPartner(getActivePartner());
      if (window.requestAnimationFrame) {
        window.requestAnimationFrame(function () {
          if (appState.drag_mode) renderCalibrationHud();
        });
      }
    } else {
      refreshState(false).then(function () {
        loadCropperImageFromPartner(getActivePartner());
        if (window.requestAnimationFrame) {
          window.requestAnimationFrame(function () {
            if (appState.drag_mode) renderCalibrationHud();
          });
        }
      });
    }
    b.on('studio:refresh', function () { refreshState(true); });
    window.addEventListener('resize', function () {
      invoke('get_viewport', {}).then(function (v) {
        if (v && v.width > 0 && v.height > 0) appState.viewport = v;
      }).catch(function () {}).then(function () {
        if (appState.drag_mode) renderCalibrationHud();
      });
    });
    b.on('studio:scene_changed', function (pl) {
      if (pl && pl.scene) {
        appState.active_scene = pl.scene;
        if (appState.drag_mode) renderCalibrationHud();
      }
    });
    b.on('ark:back', function () {
      if ($('createModal').style.display === 'flex') { $('createModal').style.display = 'none'; return; }
      if ($('importModal').style.display === 'flex') { $('importModal').style.display = 'none'; return; }
      if (appState.drag_mode) { invoke('exit_native_drag_mode', { commit: false }); return; }
      b.close('back_pressed');
    });
    b.ready();
  }

  if (window.arkWeb || document.readyState !== 'loading') {
    boot();
  } else {
    window.addEventListener('arkWebReady', boot);
    window.addEventListener('DOMContentLoaded', boot);
  }
})();
