(function(){
  var appState = { version: '', lang: 'zh-Hans', safe_mode: false, mods: [], status_text: '', ipc: null };
  var currentView = 'mods';
  var filterMode = 'all';
  var searchText = '';
  var detailModId = null;

  var I18N = {
    'zh-Hans': {
      htmlLang: 'zh-CN',
      brandSubDefault: 'Mod 管理器',
      navMods: 'Mod 列表',
      navToolbox: '工具箱',
      btnImportMod: '导入 Mod',
      btnReloadAll: '热重载',
      btnClose: '关闭',
      safeBanner: '当前处于安全模式：第三方 Mod 已暂停加载，可在工具箱中排查或退出安全模式。',
      searchPlaceholder: '搜索 Mod 名称 / ID / 作者...',
      filterAll: '全部',
      filterEnabled: '已启用',
      filterDisabled: '已禁用',
      filterExtension: '官方扩展',
      tbReloadTitle: '环境热重载',
      tbReloadDesc: '重新扫描 mods/ 目录、刷新已启用 Mod 与配置文件。',
      tbReloadBtn: '立即热重载',
      tbSafeTitle: '安全模式管理',
      tbSafeDesc: '连续启动异常时将自动进入安全模式以保护游戏可启动性。',
      tbExitSafe: '退出安全模式',
      tbExitSafeScheduled: '待重启退出安全模式',
      tbModeTitle: '界面渲染模式',
      tbModeDesc: '当前为 WebView 界面。默认使用 Cocos UI，切换后配置页也保持原生绘制。',
      tbSwitchCocos: '切换为传统 CocosUI',
      ready: '就绪',
      done: '完成',
      busyImport: '正在打开 Mod 导入...',
      busyReload: '正在热重载...',
      busyExitSafe: '正在退出安全模式...',
      incompat: '不兼容',
      incompatApi: 'API 不兼容',
      grantEnable: '授权启用',
      confirmConsent: '确认授权',
      retry: '重试',
      disable: '禁用',
      enable: '启用',
      enabled: '已启用',
      disabled: '已禁用',
      quarantined: '已隔离',
      quarantineShort: '隔离',
      awaitingConsent: '待授权',
      restartReq: '需重启生效',
      restartShort: '需重启',
      sandbox: '沙盒',
      config: '配置',
      openConfig: '打开配置',
      details: '详情',
      startDebug: '开始调试',
      stopDebug: '停止调试',
      clearData: '清空数据',
      confirmClearData: '确认永久清空存储与文件',
      uninstallMod: '卸载 Mod',
      confirmUninstall: '确认卸载并保留数据',
      uninstalled: '已卸载',
      consentPrompt: function(name, ptxt){ return '再次点击「确认授权」同意 ' + name + ' 高危权限: ' + ptxt; },
      apiIncompatStatus: function(name, err){ return name + ' API 不兼容: ' + err; },
      restartAlert: '需重启生效：状态变更需要重启游戏进程后完全生效（原生模块在进程退出前保持隔离）。',
      errorPrefix: '异常',
      quarantineAlert: '已安全隔离：该 Mod 因启动或运行崩溃被隔离，可点击下方「重试」重新尝试加载。',
      riskPrefix: '风险提醒：',
      riskFallback: '该 Mod 声明了敏感分类或高危能力，请注意账号与数据安全。',
      escalatedFrom: function(lbl, code){ return '\n← 清单声明为 ' + lbl + ' (' + code + ')，因高危修改已自动升级'; },
      runtimeNative: '原生 + Lua / 原生二进制',
      runtimeLua: 'Lua 脚本',
      nativeResident: '（原生库驻留）',
      metaLine: function(kind, mv, api, prio){ return kind + ' · 清单 v' + mv + ' · API ' + (api || '默认兼容 (v1)') + ' · 优先级 ' + prio; },
      sbOffline: '强制离线沙盒（禁止向官方服上传成绩与游玩记录）',
      sbStandard: '标准模式（不干扰官方服游玩记录）',
      sbDeclSandbox: ' [清单声明：沙盒]',
      sbDeclStandard: ' [清单声明：标准]',
      serverLine: function(official){ return '\n当前服务器：' + (official ? '官方服（严格零污染隔离）' : '社区服 / 离线环境'); },
      permPendingHead: '以下高危权限尚未授权，启用前需确认：\n• ',
      permGranted: '已通过所有请求的高危权限授权检查。',
      permNone: '无特殊权限',
      lblCategory: '功能分类',
      lblRuntime: '运行形态',
      lblAuthor: '作者',
      authorUnknown: '未知',
      lblSandbox: '沙箱策略',
      lblPackage: '包与实例',
      lblSource: '来源',
      signedAtInstall: '（安装时已验签）',
      lblStatus: '当前状态',
      lblPerms: '权限授权',
      lblIpc: 'IPC 调试',
      ipcRunning: function(port, dev){ return '本地端口 127.0.0.1:' + port + ' · 开发模式：' + (dev ? '已开启' : '已关闭'); },
      ipcToken: function(tok){ return '配对令牌：' + tok; },
      ipcStopped: 'IPC 调试服务当前未启动（可在任意 Lua Mod 详情中开启）',
      ipcStatusBar: function(port, tok, dev){ return 'IPC :' + port + ' | 令牌: ' + tok + ' | 开发模式: ' + (dev ? '开' : '关'); },
      lblDesc: '简介',
      noDesc: '无描述',
      stats: function(total, on){ return '共 ' + total + ' 项 · 已启用 ' + on; },
      emptySearch: '没有匹配的 Mod',
      emptyList: '暂无匹配项 · 可点击右上角「导入 Mod」选择 ZIP 导入'
    },
    'zh-Hant': {
      htmlLang: 'zh-Hant',
      brandSubDefault: 'Mod 管理器',
      navMods: 'Mod 列表',
      navToolbox: '工具箱',
      btnImportMod: '匯入 Mod',
      btnReloadAll: '熱重載',
      btnClose: '關閉',
      safeBanner: '目前處於安全模式：第三方 Mod 已暫停載入，可在工具箱中排查或退出安全模式。',
      searchPlaceholder: '搜尋 Mod 名稱 / ID / 作者...',
      filterAll: '全部',
      filterEnabled: '已啟用',
      filterDisabled: '已停用',
      filterExtension: '官方擴展',
      tbReloadTitle: '環境熱重載',
      tbReloadDesc: '重新掃描 mods/ 目錄、刷新已啟用 Mod 與設定檔。',
      tbReloadBtn: '立即熱重載',
      tbSafeTitle: '安全模式管理',
      tbSafeDesc: '連續啟動異常時將自動進入安全模式以保護遊戲可啟動性。',
      tbExitSafe: '退出安全模式',
      tbExitSafeScheduled: '待重啟退出安全模式',
      tbModeTitle: '介面渲染模式',
      tbModeDesc: '目前為 WebView 介面。預設使用 Cocos UI，切換後設定頁也保持原生繪製。',
      tbSwitchCocos: '切換為傳統 CocosUI',
      ready: '就緒',
      done: '完成',
      busyImport: '正在開啟 Mod 匯入...',
      busyReload: '正在熱重載...',
      busyExitSafe: '正在退出安全模式...',
      incompat: '不相容',
      incompatApi: 'API 不相容',
      grantEnable: '授權啟用',
      confirmConsent: '確認授權',
      retry: '重試',
      disable: '停用',
      enable: '啟用',
      enabled: '已啟用',
      disabled: '已停用',
      quarantined: '已隔離',
      quarantineShort: '隔離',
      awaitingConsent: '待授權',
      restartReq: '需重啟生效',
      restartShort: '需重啟',
      sandbox: '沙盒',
      config: '設定',
      openConfig: '開啟設定',
      details: '詳情',
      startDebug: '開始除錯',
      stopDebug: '停止除錯',
      clearData: '清空資料',
      confirmClearData: '確認永久清空儲存與檔案',
      uninstallMod: '解除安裝 Mod',
      confirmUninstall: '確認解除安裝並保留資料',
      uninstalled: '已解除安裝',
      consentPrompt: function(name, ptxt){ return '再次點擊「確認授權」同意 ' + name + ' 高危權限: ' + ptxt; },
      apiIncompatStatus: function(name, err){ return name + ' API 不相容: ' + err; },
      restartAlert: '需重啟生效：狀態變更需要重啟遊戲進程後完全生效（原生模組在進程退出前保持隔離）。',
      errorPrefix: '異常',
      quarantineAlert: '已安全隔離：該 Mod 因啟動或運行崩潰被隔離，可點擊下方「重試」重新嘗試載入。',
      riskPrefix: '風險提醒：',
      riskFallback: '該 Mod 聲明了敏感分類或高危能力，請注意帳號與資料安全。',
      escalatedFrom: function(lbl, code){ return '\n← 清單聲明為 ' + lbl + ' (' + code + ')，因高危修改已自動升級'; },
      runtimeNative: '原生 + Lua / 原生二進位',
      runtimeLua: 'Lua 腳本',
      nativeResident: '（原生庫駐留）',
      metaLine: function(kind, mv, api, prio){ return kind + ' · 清單 v' + mv + ' · API ' + (api || '預設相容 (v1)') + ' · 優先級 ' + prio; },
      sbOffline: '強制離線沙盒（禁止向官方服上傳成績與遊玩記錄）',
      sbStandard: '標準模式（不干擾官方服遊玩記錄）',
      sbDeclSandbox: ' [清單聲明：沙盒]',
      sbDeclStandard: ' [清單聲明：標準]',
      serverLine: function(official){ return '\n目前伺服器：' + (official ? '官方服（嚴格零污染隔離）' : '社群服 / 離線環境'); },
      permPendingHead: '以下高危權限尚未授權，啟用前需確認：\n• ',
      permGranted: '已通過所有請求的高危權限授權檢查。',
      permNone: '無特殊權限',
      lblCategory: '功能分類',
      lblRuntime: '運行形態',
      lblAuthor: '作者',
      authorUnknown: '未知',
      lblSandbox: '沙盒策略',
      lblPackage: '套件與實例',
      lblSource: '來源',
      signedAtInstall: '（安裝時已驗簽）',
      lblStatus: '目前狀態',
      lblPerms: '權限授權',
      lblIpc: 'IPC 除錯',
      ipcRunning: function(port, dev){ return '本地連接埠 127.0.0.1:' + port + ' · 開發模式：' + (dev ? '已開啟' : '已關閉'); },
      ipcToken: function(tok){ return '配對權杖：' + tok; },
      ipcStopped: 'IPC 除錯服務目前未啟動（可在任意 Lua Mod 詳情中開啟）',
      ipcStatusBar: function(port, tok, dev){ return 'IPC :' + port + ' | 權杖: ' + tok + ' | 開發模式: ' + (dev ? '開' : '關'); },
      lblDesc: '簡介',
      noDesc: '無描述',
      stats: function(total, on){ return '共 ' + total + ' 項 · 已啟用 ' + on; },
      emptySearch: '沒有符合的 Mod',
      emptyList: '暫無符合項目 · 可點擊右上角「匯入 Mod」選擇 ZIP 匯入'
    },
    'en': {
      htmlLang: 'en',
      brandSubDefault: 'Mod Manager',
      navMods: 'Mods',
      navToolbox: 'Toolbox',
      btnImportMod: 'Import Mod',
      btnReloadAll: 'Hot Reload',
      btnClose: 'Close',
      safeBanner: 'Safe Mode active: third-party mods are paused. Inspect issues or exit Safe Mode in Toolbox.',
      searchPlaceholder: 'Search mods by name, ID, or author...',
      filterAll: 'All',
      filterEnabled: 'Enabled',
      filterDisabled: 'Disabled',
      filterExtension: 'Official Ext',
      tbReloadTitle: 'Hot Reload',
      tbReloadDesc: 'Rescan mods/ and reload active Lua mods and configuration.',
      tbReloadBtn: 'Reload Now',
      tbSafeTitle: 'Safe Mode',
      tbSafeDesc: 'Automatically engages after repeated boot crashes to keep the game launchable.',
      tbExitSafe: 'Exit Safe Mode',
      tbExitSafeScheduled: 'Restart to Exit Safe Mode',
      tbModeTitle: 'UI Renderer',
      tbModeDesc: 'Currently using WebView UI. Switch back to classic CocosUI anytime.',
      tbSwitchCocos: 'Switch to Classic CocosUI',
      ready: 'Ready',
      done: 'Done',
      busyImport: 'Opening mod importer...',
      busyReload: 'Reloading mods...',
      busyExitSafe: 'Exiting Safe Mode...',
      incompat: 'Incompat.',
      incompatApi: 'API Incompatible',
      grantEnable: 'Grant & Enable',
      confirmConsent: 'Confirm Grant',
      retry: 'Retry',
      disable: 'Disable',
      enable: 'Enable',
      enabled: 'Enabled',
      disabled: 'Disabled',
      quarantined: 'Quarantined',
      quarantineShort: 'Quarantined',
      awaitingConsent: 'Needs Consent',
      restartReq: 'Restart Required',
      restartShort: 'Restart',
      sandbox: 'Sandbox',
      config: 'Config',
      openConfig: 'Open Config',
      details: 'Details',
      startDebug: 'Start Debug',
      stopDebug: 'Stop Debug',
      clearData: 'Clear Data',
      confirmClearData: 'Confirm Permanent Clear',
      uninstallMod: 'Uninstall',
      confirmUninstall: 'Confirm Uninstall (Keep Data)',
      uninstalled: 'Uninstalled',
      consentPrompt: function(name, ptxt){ return 'Click "Confirm Grant" again to allow ' + name + ' permissions: ' + ptxt; },
      apiIncompatStatus: function(name, err){ return name + ' API incompatible: ' + err; },
      restartAlert: 'Restart required: changes take full effect after restarting the game (native modules stay isolated until exit).',
      errorPrefix: 'Error',
      quarantineAlert: 'Quarantined: this mod was isolated after a startup or runtime crash. Click "Retry" below to try loading again.',
      riskPrefix: 'Risk Warning: ',
      riskFallback: 'This mod declares a sensitive category or high-risk capability. Protect your account and save data.',
      escalatedFrom: function(lbl, code){ return '\n<- Manifest declared ' + lbl + ' (' + code + '), escalated due to high-risk capabilities'; },
      runtimeNative: 'Native + Lua / Binary',
      runtimeLua: 'Lua Script',
      nativeResident: ' (Native Resident)',
      metaLine: function(kind, mv, api, prio){ return kind + ' · Manifest v' + mv + ' · API ' + (api || 'Default (v1)') + ' · Priority ' + prio; },
      sbOffline: 'Forced Offline Sandbox (blocks score/play uploads to official server)',
      sbStandard: 'Standard Mode (does not interfere with official server)',
      sbDeclSandbox: ' [Manifest: Sandbox]',
      sbDeclStandard: ' [Manifest: Standard]',
      serverLine: function(official){ return '\nServer: ' + (official ? 'Official (Strict Zero-Pollution Isolation)' : 'Community / Offline'); },
      permPendingHead: 'Pending high-risk permissions require confirmation:\n• ',
      permGranted: 'All requested high-risk permissions have been granted.',
      permNone: 'No special permissions',
      lblCategory: 'Category',
      lblRuntime: 'Runtime',
      lblAuthor: 'Author',
      authorUnknown: 'Unknown',
      lblSandbox: 'Sandbox Policy',
      lblPackage: 'Package & State',
      lblSource: 'Source',
      signedAtInstall: ' (Signed & Verified)',
      lblStatus: 'Status',
      lblPerms: 'Permissions',
      lblIpc: 'IPC Debug',
      ipcRunning: function(port, dev){ return 'Localhost 127.0.0.1:' + port + ' · Dev Mode: ' + (dev ? 'ON' : 'OFF'); },
      ipcToken: function(tok){ return 'Pairing Token: ' + tok; },
      ipcStopped: 'IPC debug server is stopped (start from any Lua mod details)',
      ipcStatusBar: function(port, tok, dev){ return 'IPC :' + port + ' | Token: ' + tok + ' | Dev Mode: ' + (dev ? 'ON' : 'OFF'); },
      lblDesc: 'Description',
      noDesc: 'No description',
      stats: function(total, on){ return total + ' total · ' + on + ' enabled'; },
      emptySearch: 'No matching mods',
      emptyList: 'No mods found · Click "Import Mod" above to install a ZIP/.amod package'
    }
  };

  function tr(){
    return I18N[appState.lang] || I18N['zh-Hans'];
  }

  function applyStaticLocale(){
    var L = tr();
    document.documentElement.lang = L.htmlLang;
    document.getElementById('navMods').textContent = L.navMods;
    document.getElementById('navToolbox').textContent = L.navToolbox;
    document.getElementById('btnImportMod').textContent = L.btnImportMod;
    document.getElementById('btnReloadAll').textContent = L.btnReloadAll;
    document.getElementById('btnClose').textContent = L.btnClose + ' \u00d7';
    document.getElementById('safeBanner').textContent = L.safeBanner;
    document.getElementById('searchInput').placeholder = L.searchPlaceholder;
    document.querySelectorAll('.chip').forEach(function(ch){
      var f = ch.getAttribute('data-filter');
      if(f === 'all') ch.textContent = L.filterAll;
      else if(f === 'enabled') ch.textContent = L.filterEnabled;
      else if(f === 'disabled') ch.textContent = L.filterDisabled;
      else if(f === 'extension') ch.textContent = L.filterExtension;
    });
    document.getElementById('tbReloadTitle').textContent = L.tbReloadTitle;
    document.getElementById('tbReloadDesc').textContent = L.tbReloadDesc;
    document.getElementById('tbReload').textContent = L.tbReloadBtn;
    document.getElementById('tbSafeTitle').textContent = L.tbSafeTitle;
    document.getElementById('tbSafeDesc').textContent = L.tbSafeDesc;
    document.getElementById('tbModeTitle').textContent = L.tbModeTitle;
    document.getElementById('tbModeDesc').textContent = L.tbModeDesc;
    document.getElementById('tbSwitchCocos').textContent = L.tbSwitchCocos;
  }

  function setStatus(text){
    document.getElementById('statusText').textContent = text || tr().ready;
  }

  function invoke(method, payload){
    if(!window.arkWeb) return Promise.reject(new Error('arkWeb unavailable'));
    return window.arkWeb.invoke(method, payload || {});
  }

  function refreshState(){
    return invoke('get_state', {}).then(function(st){
      if(st && typeof st === 'object'){
        appState = st;
        render();
      }
    }).catch(function(e){ setStatus(String(e && e.message || e)); });
  }

  function switchView(view){
    currentView = view;
    document.getElementById('viewMods').style.display = view === 'mods' ? 'flex' : 'none';
    document.getElementById('viewToolbox').style.display = view === 'toolbox' ? 'flex' : 'none';
    document.querySelectorAll('.nav-pill').forEach(function(el){
      el.classList.toggle('active', el.getAttribute('data-view') === view);
    });
  }

  function createToggleButton(m){
    var L = tr();
    var tog = document.createElement('button');
    var needsConsent = !!m.awaiting_consent;
    var targetEnabled = !!(m.quarantined || !m.enabled);
    var isPrimary = (!m.enabled) || !!m.quarantined || needsConsent;
    tog.className = 'btn ' + (m.incompatible_api ? 'btn-ghost' : (isPrimary ? 'btn-primary' : 'btn-secondary'));
    tog.textContent = m.incompatible_api ? L.incompat
      : (needsConsent ? L.grantEnable
      : (m.quarantined ? L.retry : (m.enabled ? L.disable : L.enable)));
    tog.disabled = !!m.incompatible_api;
    tog.onclick = function(){
      var curL = tr();
      if(m.incompatible_api){
        setStatus(curL.apiIncompatStatus(m.name || m.id, m.last_error || ''));
        return;
      }
      if(needsConsent && !tog.dataset.consentArmed){
        tog.dataset.consentArmed = '1';
        tog.className = 'btn btn-danger';
        tog.textContent = curL.confirmConsent;
        var ptxt = (m.pending_permissions && m.pending_permissions.length) ? m.pending_permissions.join(', ') : '';
        setStatus(curL.consentPrompt(m.name || m.id, ptxt));
        return;
      }
      tog.disabled = true;
      invoke('toggle_mod', { id: m.id, enabled: targetEnabled, grant_consent: needsConsent }).then(function(res){
        if(res && res.message) setStatus(res.message);
        return refreshState();
      }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){
        tog.disabled = !!m.incompatible_api;
      });
    };
    return tog;
  }

  function appendDetailRow(body, label, value, codeText){
    var row = document.createElement('div');
    row.className = 'kv';
    var b = document.createElement('b'); b.textContent = label;
    var s = document.createElement('span'); s.textContent = value;
    if(codeText){
      var code = document.createElement('div');
      code.className = 'detail-code';
      code.textContent = codeText;
      s.appendChild(code);
    }
    row.appendChild(b); row.appendChild(s);
    body.appendChild(row);
  }

  function appendDetailAlert(body, kind, text){
    var box = document.createElement('div');
    box.className = 'detail-alert ' + (kind === 'err' ? 'detail-alert-err' : 'detail-alert-warn');
    box.textContent = text;
    body.appendChild(box);
  }

  function openDetail(m){
    var L = tr();
    detailModId = m.id;
    document.getElementById('dName').textContent = m.name || m.id;
    document.getElementById('dMeta').textContent = m.id + ' · v' + (m.version || '0.0.0');
    var body = document.getElementById('dBody');
    body.innerHTML = '';

    var diagLines = [];
    if(m.requires_restart){
      diagLines.push(L.restartAlert);
    }
    if(m.last_error){
      diagLines.push((m.blocked_stage || L.errorPrefix) + '  ' + m.last_error);
    } else if(m.quarantined){
      diagLines.push(L.quarantineAlert);
    }
    if(diagLines.length){
      appendDetailAlert(body, (m.quarantined || m.incompatible_api || m.last_error) ? 'err' : 'warn', diagLines.join('\n'));
    }

    if(m.risk_warning || m.risk_reason){
      appendDetailAlert(body, 'warn', L.riskPrefix + (m.risk_reason || L.riskFallback));
    }

    var dispCode = m.type || 'VIS';
    var dispLbl = m.type_label || dispCode;
    var declCode = m.declared_type || dispCode;
    var declLbl = m.declared_type_label || declCode;
    var catText = dispLbl + ' (' + dispCode + ')';
    if(declCode && declCode !== dispCode){
      catText += L.escalatedFrom(declLbl, declCode);
    }

    var runtimeKind = m.is_native ? L.runtimeNative : L.runtimeLua;
    if(m.native_active) runtimeKind += L.nativeResident;
    var metaLine = L.metaLine(runtimeKind, m.manifest_version || 1, m.loader_api || '', m.priority || 0);

    var sbLine = m.sandbox_enforced ? L.sbOffline : L.sbStandard;
    if(typeof m.sandbox_declared === 'boolean'){
      sbLine += m.sandbox_declared ? L.sbDeclSandbox : L.sbDeclStandard;
    }
    sbLine += L.serverLine(!!m.server_is_official);

    var statusText = m.state_tag || (m.incompatible_api ? L.incompatApi
      : (m.awaiting_consent ? L.awaitingConsent
      : (m.quarantined ? L.quarantined
      : (m.requires_restart ? L.restartReq : (m.enabled ? L.enabled : L.disabled)))));

    var pendingLabels = (m.pending_permission_labels && m.pending_permission_labels.length)
      ? m.pending_permission_labels : (m.pending_permissions || []);
    var permText;
    if(pendingLabels.length){
      permText = L.permPendingHead + pendingLabels.join('\n• ');
    } else if(m.permissions && m.permissions.length){
      permText = m.permissions.join(', ');
    } else if(m.high_risk_capabilities && m.high_risk_capabilities > 0){
      permText = L.permGranted;
    } else {
      permText = L.permNone;
    }

    appendDetailRow(body, L.lblCategory, catText);
    appendDetailRow(body, L.lblRuntime, metaLine);
    appendDetailRow(body, L.lblAuthor, m.author || L.authorUnknown);
    appendDetailRow(body, L.lblSandbox, sbLine);
    if(m.package_status) appendDetailRow(body, L.lblPackage, m.package_status);
    if(m.source) appendDetailRow(body, L.lblSource, m.source + (m.integrity === 'verified_at_install' ? L.signedAtInstall : ''));
    appendDetailRow(body, L.lblStatus, statusText);
    appendDetailRow(body, L.lblPerms, permText);

    if(m.protected && !m.virtual_extension){
      var ipc = appState.ipc || {};
      if(ipc.running){
        var ipcSummary = L.ipcRunning(ipc.port || 0, !!ipc.developer_mode);
        appendDetailRow(body, L.lblIpc, ipcSummary, ipc.token ? L.ipcToken(ipc.token) : '');
      } else {
        appendDetailRow(body, L.lblIpc, L.ipcStopped);
      }
    }

    appendDetailRow(body, L.lblDesc, m.description || L.noDesc);

    var foot = document.getElementById('dFoot');
    foot.innerHTML = '';
    var ipcInfo = appState.ipc || {};

    if(m.protected && !m.virtual_extension && ipcInfo.running && ipcInfo.owner_mod_id === 'ark.mod_manager'){
      var stopDbg = document.createElement('button');
      stopDbg.className = 'btn btn-secondary';
      stopDbg.textContent = L.stopDebug;
      stopDbg.onclick = function(){
        stopDbg.disabled = true;
        invoke('ipc_stop_debug', {}).then(function(res){
          if(res && res.message) setStatus(res.message);
          return refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){ stopDbg.disabled = false; });
      };
      foot.appendChild(stopDbg);
    }

    if(!m.protected && !m.virtual_extension && !m.is_native && ipcInfo.can_start){
      var startDbg = document.createElement('button');
      startDbg.className = 'btn btn-secondary';
      startDbg.textContent = L.startDebug;
      startDbg.onclick = function(){
        startDbg.disabled = true;
        invoke('ipc_start_debug', { id: m.id }).then(function(res){
          if(res && res.message) setStatus(res.message);
          return refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){ startDbg.disabled = false; });
      };
      foot.appendChild(startDbg);
    }

    if(!m.protected && !m.virtual_extension){
      foot.appendChild(createToggleButton(m));
    }

    if(m.has_config){
      var cfgBtn = document.createElement('button');
      cfgBtn.className = 'btn btn-primary';
      cfgBtn.textContent = L.openConfig;
      cfgBtn.onclick = function(){
        closeDetail();
        invoke('open_config', { id: m.id, name: m.name || m.id }).catch(function(e){ setStatus(String(e && e.message || e)); });
      };
      foot.appendChild(cfgBtn);
    }
    if(!m.protected && !m.virtual_extension){
      if(!m.enabled && !m.loaded && !m.requires_restart){
        var clear = document.createElement('button');
        clear.className = 'btn btn-danger';
        clear.textContent = L.clearData;
        clear.onclick = function(){
          if(!clear.dataset.armed){
            clear.dataset.armed = '1';
            clear.textContent = tr().confirmClearData;
            return;
          }
          invoke('clear_mod_data', { id: m.id, confirm: true }).then(function(res){
            closeDetail();
            setStatus(res.message);
            refreshState();
          }).catch(function(e){ setStatus(String(e && e.message || e)); });
        };
        foot.appendChild(clear);
      }
      var delBtn = document.createElement('button');
      delBtn.className = 'btn btn-danger';
      delBtn.textContent = L.uninstallMod;
      delBtn.onclick = function(){
        if(!delBtn.dataset.armed){
          delBtn.dataset.armed = '1';
          delBtn.textContent = tr().confirmUninstall;
          return;
        }
        invoke('uninstall_mod', { id: m.id }).then(function(res){
          closeDetail();
          setStatus((res && res.message) || tr().uninstalled);
          refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); });
      };
      foot.appendChild(delBtn);
    }
    document.getElementById('detailDrawer').style.display = 'flex';
  }

  function closeDetail(){
    detailModId = null;
    document.getElementById('detailDrawer').style.display = 'none';
  }

  function render(){
    applyStaticLocale();
    var L = tr();
    document.getElementById('brandTitle').textContent = 'ArkModLoader ' + (appState.version || '');
    if(appState.server_tag || appState.mode_tag){
      document.getElementById('brandSub').textContent = [appState.server_tag, appState.mode_tag].filter(Boolean).join(' · ');
    } else {
      document.getElementById('brandSub').textContent = L.brandSubDefault;
    }
    document.getElementById('safeBanner').style.display = appState.safe_mode ? 'block' : 'none';
    var exitSafeBtn = document.getElementById('tbExitSafe');
    exitSafeBtn.style.display = appState.safe_mode ? 'inline-block' : 'none';
    exitSafeBtn.textContent = appState.safe_mode_exit_scheduled ? L.tbExitSafeScheduled : L.tbExitSafe;

    if(appState.status_text){
      setStatus(appState.status_text);
    } else if(appState.ipc && appState.ipc.running && appState.ipc.token_short){
      setStatus(L.ipcStatusBar(appState.ipc.port || 0, appState.ipc.token_short, !!appState.ipc.developer_mode));
    } else {
      setStatus(L.ready);
    }

    var tools = document.getElementById('toolActions');
    tools.innerHTML = '';
    (appState.tools || []).forEach(function(tool){
      var card = document.createElement('section');
      card.className = 'tool-card';
      var title = document.createElement('h3');
      title.textContent = tool.title;
      var description = document.createElement('p');
      description.textContent = tool.description;
      var button = document.createElement('button');
      button.className = 'btn btn-' + (tool.style || 'secondary');
      button.textContent = tool.button;
      button.onclick = function(){
        button.disabled = true;
        invoke('run_tool', {id: tool.id}).then(function(res){
          if(res && res.message) setStatus(res.message);
          return refreshState();
        }).catch(function(e){ setStatus(String(e && e.message || e)); }).then(function(){ button.disabled = false; });
      };
      card.appendChild(title); card.appendChild(description); card.appendChild(button);
      tools.appendChild(card);
    });
    var mods = appState.mods || [];
    var enabledCount = mods.filter(function(m){ return m.enabled; }).length;
    document.getElementById('statsText').textContent = L.stats(mods.length, enabledCount);

    var q = searchText.trim().toLowerCase();
    var filtered = mods.filter(function(m){
      if(filterMode === 'enabled' && !m.enabled) return false;
      if(filterMode === 'disabled' && m.enabled) return false;
      if(filterMode === 'extension' && !m.virtual_extension && !m.protected) return false;
      if(!q) return true;
      return (m.name||'').toLowerCase().indexOf(q) >= 0
          || (m.id||'').toLowerCase().indexOf(q) >= 0
          || (m.author||'').toLowerCase().indexOf(q) >= 0;
    });

    var grid = document.getElementById('modList');
    grid.innerHTML = '';
    if(!filtered.length){
      var empty = document.createElement('div');
      empty.className = 'empty';
      empty.textContent = q ? L.emptySearch : L.emptyList;
      grid.appendChild(empty);
    } else {
      filtered.forEach(function(m){
        var card = document.createElement('div');
        var cardTone = (m.incompatible_api || m.quarantined) ? 'is-err'
          : ((m.awaiting_consent || m.requires_restart) ? 'is-warn'
          : ((m.protected || m.virtual_extension) ? 'is-core'
          : (m.enabled ? 'is-on' : 'is-off')));
        card.className = 'mod-card ' + cardTone;

        var head = document.createElement('div');
        head.className = 'mod-head';
        var titles = document.createElement('div');
        var name = document.createElement('div');
        name.className = 'mod-name';
        name.textContent = m.name || m.id;
        var idEl = document.createElement('div');
        idEl.className = 'mod-id';
        idEl.textContent = m.id + ' · v' + (m.version || '0.0.0');
        titles.appendChild(name); titles.appendChild(idEl);

        var badges = document.createElement('div');
        badges.className = 'badges';
        var bType = document.createElement('span');
        bType.className = 'badge b-type';
        bType.textContent = m.type || 'VIS';
        badges.appendChild(bType);

        if(m.sandbox_enforced){
          var bSb = document.createElement('span');
          bSb.className = 'badge b-warn';
          bSb.textContent = L.sandbox;
          badges.appendChild(bSb);
        }

        var bSt = document.createElement('span');
        var stCls = m.incompatible_api || m.quarantined ? 'b-err'
          : (m.awaiting_consent || m.requires_restart ? 'b-warn' : (m.enabled ? 'b-on' : 'b-off'));
        var stTxt = m.incompatible_api ? L.incompat
          : (m.quarantined ? L.quarantineShort
          : (m.awaiting_consent ? L.awaitingConsent
          : (m.requires_restart ? L.restartShort : (m.enabled ? L.enable : L.disable))));
        bSt.className = 'badge ' + stCls;
        bSt.textContent = stTxt;
        badges.appendChild(bSt);
        head.appendChild(titles); head.appendChild(badges);
        card.appendChild(head);

        var desc = document.createElement('div');
        desc.className = 'mod-desc';
        desc.textContent = m.last_error && (m.quarantined || m.incompatible_api)
          ? (L.errorPrefix + ': ' + m.last_error)
          : (m.description || '');
        card.appendChild(desc);

        var acts = document.createElement('div');
        acts.className = 'mod-actions';
        if(!m.protected && !m.virtual_extension){
          acts.appendChild(createToggleButton(m));
        }
        if(m.has_config){
          var cfg = document.createElement('button');
          cfg.className = 'btn btn-primary';
          cfg.textContent = L.config;
          cfg.onclick = function(){
            invoke('open_config', { id: m.id, name: m.name || m.id }).catch(function(e){ setStatus(String(e && e.message || e)); });
          };
          acts.appendChild(cfg);
        }
        var det = document.createElement('button');
        det.className = 'btn btn-ghost';
        det.textContent = L.details;
        det.onclick = function(){ openDetail(m); };
        acts.appendChild(det);

        card.appendChild(acts);
        grid.appendChild(card);
      });
    }

    if(detailModId){
      var fresh = null;
      for(var i = 0; i < mods.length; i++){
        if(mods[i].id === detailModId){ fresh = mods[i]; break; }
      }
      if(fresh) openDetail(fresh);
      else closeDetail();
    }
  }

  document.getElementById('navMods').onclick = function(){ switchView('mods'); };
  document.getElementById('navToolbox').onclick = function(){ switchView('toolbox'); };
  document.getElementById('btnClose').onclick = function(){ if(window.arkWeb) window.arkWeb.close('user_close'); };
  document.getElementById('dClose').onclick = closeDetail;
  document.getElementById('searchInput').oninput = function(e){ searchText = e.target.value || ''; render(); };
  document.querySelectorAll('.chip').forEach(function(ch){
    ch.onclick = function(){
      filterMode = ch.getAttribute('data-filter') || 'all';
      document.querySelectorAll('.chip').forEach(function(x){ x.classList.toggle('active', x === ch); });
      render();
    };
  });

  function runAction(method, busyText){
    setStatus(busyText);
    invoke(method, {}).then(function(res){
      setStatus((res && res.message) || tr().done);
      refreshState();
    }).catch(function(e){ setStatus(String(e && e.message || e)); });
  }
  document.getElementById('btnImportMod').onclick = function(){ runAction('import_mod', tr().busyImport); };
  document.getElementById('btnReloadAll').onclick = function(){ runAction('reload_all', tr().busyReload); };
  document.getElementById('tbReload').onclick = function(){ runAction('reload_all', tr().busyReload); };
  document.getElementById('tbExitSafe').onclick = function(){ runAction('exit_safe_mode', tr().busyExitSafe); };
  document.getElementById('tbSwitchCocos').onclick = function(){
    invoke('switch_to_cocos', {}).catch(function(e){ setStatus(String(e && e.message || e)); });
  };

  var booted = false;
  function focusModById(modId){
    if(!modId) return;
    currentView = 'mods';
    detailModId = String(modId);
    render();
  }
  function boot(){
    if(booted || !window.arkWeb) return;
    booted = true;
    if(window.arkWeb.initialData){
      appState = window.arkWeb.initialData;
      if(appState.initial_detail_mod_id){ detailModId = String(appState.initial_detail_mod_id); }
      render();
    } else {
      refreshState();
    }
    window.arkWeb.on('ark:back', function(){
      if(detailModId) closeDetail();
      else window.arkWeb.close('back_pressed');
    });
    window.arkWeb.on('manager:refresh', refreshState);
    window.arkWeb.on('manager:focus_mod', function(payload){
      var id = payload && payload.mod_id;
      if(!id) return;
      invoke('get_state', {}).then(function(st){
        appState = st || appState;
        focusModById(id);
      }).catch(function(){ focusModById(id); });
    });
    window.arkWeb.ready();
  }
  if(window.arkWeb) boot();
  else window.addEventListener('arkWebReady', boot);
})();
