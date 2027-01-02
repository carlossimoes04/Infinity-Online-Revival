const invoke = (cmd, args = {}) => window.__TAURI__.core.invoke(cmd, args);

let dashboard = null;
let currentFilter = "all";
let cachedToyboxes = [];
let selectedToyboxId = null;
let cachedOnlineClients = [];
let cachedSessions = [];
let activeTab = "portal";
let currentIncomingInvite = null;
const dismissedInviteIds = new Set();

function toast(msg, type = "ok") {
  const el = document.createElement("div");
  el.className = `toast ${type}`;
  el.textContent = msg;
  document.getElementById("toastContainer").appendChild(el);
  setTimeout(() => el.remove(), 3800);
}

function initials(name) {
  if (!name) return "IN";
  const parts = name.trim().split(/\s+/);
  return (parts[0][0] + (parts[1]?.[0] || parts[0][1] || "")).toUpperCase();
}

function escapeHtml(s) {
  return String(s ?? "")
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
}

// ---------------------------------------------------------------------------
// Toy Box Spark Backdrop Canvas
// ---------------------------------------------------------------------------
function initSparks() {
  const canvas = document.getElementById("sparkCanvas");
  const ctx = canvas.getContext("2d");
  const sparks = [];
  const resize = () => {
    canvas.width = window.innerWidth;
    canvas.height = window.innerHeight;
  };
  resize();
  window.addEventListener("resize", resize);

  for (let i = 0; i < 38; i++) {
    sparks.push({
      x: Math.random() * canvas.width,
      y: Math.random() * canvas.height,
      r: 1.2 + Math.random() * 2.4,
      vx: (Math.random() - 0.5) * 0.25,
      vy: -0.18 - Math.random() * 0.36,
      alpha: 0.22 + Math.random() * 0.5,
      gold: Math.random() > 0.55,
    });
  }

  function tick() {
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    for (const s of sparks) {
      s.x += s.vx;
      s.y += s.vy;
      if (s.y < -10) {
        s.y = canvas.height + 10;
        s.x = Math.random() * canvas.width;
      }
      ctx.beginPath();
      ctx.arc(s.x, s.y, s.r, 0, Math.PI * 2);
      ctx.fillStyle = s.gold
        ? `rgba(255, 214, 56, ${s.alpha})`
        : `rgba(182, 238, 255, ${s.alpha})`;
      ctx.fill();
    }
    requestAnimationFrame(tick);
  }
  tick();
}

// ---------------------------------------------------------------------------
// Navigation
// ---------------------------------------------------------------------------
function switchTab(tabName) {
  activeTab = tabName;
  document.querySelectorAll(".nav-item").forEach((btn) => {
    btn.classList.toggle("active", btn.dataset.tab === tabName);
  });
  document.querySelectorAll(".tab-panel").forEach((panel) => {
    panel.classList.toggle("active", panel.id === `tab-${tabName}`);
  });
  if (tabName === "toyboxes") loadToyboxes();
  if (tabName === "friends") loadFriends();
  if (tabName === "sessions") {
    loadOnlineClients();
    loadSessions();
  }
  if (tabName === "base") {
    refreshBaseStatus();
  }
}

// ---------------------------------------------------------------------------
// Infinity Base Visualizer (Phase 5)
// ---------------------------------------------------------------------------
let baseSettingsSynced = false;

function applyPadGlow(padEl, rgb, connected, hasWarning) {
  if (!padEl) return;
  if (!connected) {
    padEl.style.borderColor = "rgba(90, 140, 200, 0.25)";
    padEl.style.boxShadow = "none";
    return;
  }
  const [r, g, b] = hasWarning ? [255, 140, 0] : rgb;
  padEl.style.borderColor = `rgb(${r}, ${g}, ${b})`;
  padEl.style.boxShadow = `0 0 26px rgba(${r}, ${g}, ${b}, 0.55), inset 0 0 20px rgba(${r}, ${g}, ${b}, 0.22)`;
}

function renderPadSlot(containerEl, toys, emptyText, isHex) {
  if (!containerEl) return;
  if (!toys || toys.length === 0) {
    containerEl.innerHTML = `<div class="pad-empty">${escapeHtml(emptyText)}</div>`;
    return;
  }

  // Primary toy: prefer Avatar/PlaySet/ToyBoxGame first, else first disc
  const primaryIdx = toys.findIndex(
    (t) => t.category === "Avatar" || t.category === "Play Set" || t.category === "Toy Box Game"
  );
  const primary = primaryIdx >= 0 ? toys[primaryIdx] : toys[0];
  const extras = toys.filter((_, i) => i !== (primaryIdx >= 0 ? primaryIdx : 0));

  const artHtml = primary.artwork_data_url
    ? `<img class="pad-art" src="${primary.artwork_data_url}" alt="${escapeHtml(primary.display_name)}" />`
    : `<div class="pad-art-fallback">${isHex ? "⬡" : "★"}</div>`;

  const warnHtml = primary.warning
    ? `<div class="pad-toy-warn">⚠ ${escapeHtml(primary.warning)}</div>`
    : "";

  let stackHtml = "";
  if (extras.length > 0) {
    const chips = extras
      .map((d) => {
        const thumb = d.artwork_data_url
          ? `<img src="${d.artwork_data_url}" alt="" />`
          : `<span>●</span>`;
        return `<div class="pad-disc-chip" title="${escapeHtml(d.display_name)} (${escapeHtml(d.category)})">${thumb}<span>${escapeHtml(d.display_name)}</span></div>`;
      })
      .join("");
    stackHtml = `<div class="pad-disc-stack">${chips}</div>`;
  }

  containerEl.innerHTML = `
    ${artHtml}
    <div class="pad-toy-name" title="${escapeHtml(primary.display_name)}">${escapeHtml(primary.display_name)}</div>
    <div class="pad-toy-meta">${escapeHtml(primary.category)} • #${primary.model_id}</div>
    ${warnHtml}
    ${stackHtml}
  `;
}

async function refreshBaseStatus() {
  let st = null;
  try {
    st = await invoke("get_base_status");
  } catch (_) {
    return;
  }

  const badge = document.getElementById("badgeBase");
  if (badge) {
    badge.textContent = st.connected ? String(st.total_toys) : "--";
  }

  const hwDot = document.getElementById("baseHwDot");
  const hwTitle = document.getElementById("baseHwTitle");
  const hwSub = document.getElementById("baseHwSub");
  const gamePill = document.getElementById("baseGameLinkPill");

  if (hwDot) {
    hwDot.className = st.connected ? "dot online" : "dot";
  }
  if (hwTitle) {
    hwTitle.textContent = st.connected ? st.description : "No Disney Infinity Base connected";
  }
  if (hwSub) {
    hwSub.textContent = st.connected
      ? `${st.family} • Read-Only ID mode (PC save progression used)`
      : "Plug in a PS3 / PS4 / Wii / Wii U, Xbox 360, or Xbox One base via USB (Read-Only ID mode).";
  }
  if (gamePill) {
    gamePill.innerHTML = st.game_connected
      ? `<span class="dot online"></span><span>Game: Connected</span>`
      : `<span class="dot"></span><span>Game: Waiting</span>`;
  }

  // Xbox WinUSB driver diagnostic banner
  const xbBanner = document.getElementById("baseXboxBanner");
  if (xbBanner) {
    const needsDriver = (st.xbox_diagnostics || []).filter((d) => !d.winusb_ready);
    if (needsDriver.length > 0) {
      const first = needsDriver[0];
      xbBanner.classList.remove("hidden");
      xbBanner.innerHTML = `<strong>Xbox Base Detected (${escapeHtml(first.family)} ${escapeHtml(first.vid)}:${escapeHtml(first.pid)}):</strong> Current Windows driver is <code>${escapeHtml(first.service_name)}</code>. Bind <strong>WinUSB</strong> once using <strong>Zadig</strong> so Base Revival can communicate with it.`;
    } else {
      xbBanner.classList.add("hidden");
    }
  }

  // Sync quick settings inputs once on initial load
  if (!baseSettingsSynced) {
    baseSettingsSynced = true;
    const sel = document.getElementById("baseRemovalMode");
    const chk = document.getElementById("baseLedsEnabled");
    const rng = document.getElementById("baseLedBrightness");
    const val = document.getElementById("baseBrightnessVal");
    if (sel) sel.value = st.removal_mode || "authentic";
    if (chk) chk.checked = !!st.leds_enabled;
    if (rng) rng.value = String(st.led_brightness ?? 100);
    if (val) val.textContent = `${st.led_brightness ?? 100}%`;
  }

  renderPadSlot(document.getElementById("padHexContent"), st.hex, "Place Play Set or Hex Disc", true);
  renderPadSlot(document.getElementById("padP1Content"), st.player1, "Place Figure", false);
  renderPadSlot(document.getElementById("padP2Content"), st.player2, "Place Figure", false);

  applyPadGlow(document.getElementById("padHex"), st.hex_led, st.connected, st.hex.some((t) => !!t.warning));
  applyPadGlow(document.getElementById("padP1"), st.p1_led, st.connected, st.player1.some((t) => !!t.warning));
  applyPadGlow(document.getElementById("padP2"), st.p2_led, st.connected, st.player2.some((t) => !!t.warning));
}

// ---------------------------------------------------------------------------
// Dashboard & Logs
// ---------------------------------------------------------------------------
async function refreshDashboard() {
  try {
    dashboard = await invoke("get_dashboard");
  } catch (e) {
    toast(`Failed to load status: ${e}`, "error");
    return;
  }

  const d = dashboard;
  const user = d.active_session?.user;
  const displayName = user?.display_name || "No Account";
  const username = user?.username || "—";

  // Topbar & Sidebar
  document.getElementById("sidebarAvatar").textContent = initials(displayName);
  document.getElementById("sidebarName").textContent = displayName;
  document.getElementById("sidebarModpack").textContent = d.modpack_hash;
  document.getElementById("badgeToyboxes").textContent = d.stats.total_toyboxes;
  document.getElementById("badgeFriends").textContent = d.stats.total_friends;
  document.getElementById("badgeSessions").textContent = d.stats.total_sessions;

  const dot = document.getElementById("serverDot");
  dot.className = `dot ${d.backend_running ? "online" : "error"}`;
  document.getElementById("sidebarServerText").textContent = d.backend_running
    ? (d.config.server_mode === "remote" ? "Remote Bridge" : `Local :${d.backend_port}`)
    : "Stopped";

  // KPIs
  document.getElementById("kpiToyboxes").textContent = d.stats.total_toyboxes;
  document.getElementById("kpiFriends").textContent = d.stats.total_friends;
  document.getElementById("kpiSessions").textContent = d.stats.total_sessions;
  document.getElementById("kpiUsers").textContent = d.stats.total_users;

  // Pills
  const pillDll = document.getElementById("pillDll");
  const dllMap = {
    installed: ["ok", "online", "Proxy DLL: Active (Conditional)"],
    outdated: ["gold", "warn", "Proxy DLL: Update available"],
    not_installed: ["gold", "warn", "Proxy DLL: Auto-installs on play"],
    missing_game: ["warn", "error", "Game folder not set"],
  };
  const [pillCls, dotCls, dllTxt] = dllMap[d.dll.state] || ["", "", d.dll.message];
  pillDll.className = `pill ${pillCls}`;
  pillDll.innerHTML = `<span class="dot ${dotCls}"></span><span>${escapeHtml(dllTxt)}</span>`;

  const pillBridge = document.getElementById("pillBridge");
  pillBridge.innerHTML = `<span class="dot ${d.backend_running ? "online" : "error"}"></span><span>${
    d.backend_running ? `Bridge: 127.0.0.1:${d.backend_port}` : "Bridge offline"
  }</span>`;

  document.getElementById("pillModpack").textContent = `Modpack Hash: ${d.modpack_hash}`;
  document.getElementById("sessionModpackPill").textContent = `Your Modpack: ${d.modpack_hash}`;
  const nnPill = document.getElementById("sessionNatNegPill");
  if (nnPill) {
    const r = d.relay_port_range || [28100, 28200];
    nnPill.textContent = d.natneg_port
      ? `NATNeg :${d.natneg_port} • Relay :${r[0]}-${r[1]}`
      : "NATNeg/Relay offline";
  }

  // Launch button state
  const btnLaunch = document.getElementById("btnLaunchOnline");
  const insts = d.running_instances || [];
  if (insts.length > 0) {
    btnLaunch.classList.add("running");
    document.getElementById("launchLabel").textContent =
      insts.length === 1 ? "● GAME RUNNING" : `● ${insts.length} WINDOWS ACTIVE`;
    document.getElementById("launchSub").textContent = insts
      .map((i) => `#${i.slot} ${i.display_name} (PID ${i.pid})`)
      .join(" • ");
  } else {
    btnLaunch.classList.remove("running");
    document.getElementById("launchLabel").textContent = "▶ PLAY ONLINE";
    document.getElementById("launchSub").textContent = d.config.auto_login
      ? `Auto-Login (${displayName}) • No F9 needed`
      : `Manual login (F9) • ${displayName}`;
  }

  // Friends header
  document.getElementById("myFriendUsername").textContent = username;
  document.getElementById("myFriendSwid").textContent = user?.swid || "—";

  // Account tab
  document.getElementById("accAvatar").textContent = initials(displayName);
  document.getElementById("accDisplayName").textContent = displayName;
  document.getElementById("accUsername").textContent = `@${username}`;
  document.getElementById("accSwid").textContent = user?.swid || "—";

  const accList = document.getElementById("accountsList");
  accList.innerHTML = d.accounts.length
    ? d.accounts
        .map(
          (a) => `
      <div class="account-row">
        <div>
          <strong>${escapeHtml(a.display_name)}</strong>
          <span class="muted"> (@${escapeHtml(a.username)})</span>
        </div>
        ${
          a.swid === user?.swid
            ? `<span class="pill ok">Active</span>`
            : `<button class="btn-ghost xs" onclick="prefillLogin('${escapeHtml(a.username)}')">Use</button>`
        }
      </div>`
        )
        .join("")
    : `<div class="muted">No accounts found.</div>`;

  // Settings tab (populate only if user isn't actively typing)
  if (document.activeElement?.tagName !== "INPUT" && document.activeElement?.tagName !== "SELECT") {
    document.getElementById("cfgGameDir").value = d.config.game_dir;
    document.getElementById("cfgServerMode").value = d.config.server_mode;
    document.getElementById("cfgLocalPort").value = d.config.local_port;
    document.getElementById("cfgAllowLan").checked = d.config.allow_lan;
    const pubHostEl = document.getElementById("cfgPublicHost");
    if (pubHostEl) pubHostEl.value = d.config.public_host || "";
    document.getElementById("cfgRemoteUrl").value = d.config.remote_url;
    const dispEl = document.getElementById("cfgDisplayMode");
    if (dispEl) dispEl.value = d.config.display_mode || "borderless";
    document.getElementById("cfgAutoLogin").checked = d.config.auto_login;
    const uatEl = document.getElementById("cfgUnlockAllToys");
    if (uatEl) uatEl.checked = Boolean(d.config.unlock_all_toys);
    const psEl = document.getElementById("cfgPlaysetMp");
    if (psEl) psEl.checked = Boolean(d.config.playset_multiplayer);
    document.getElementById("cfgDebugConsole").checked = d.config.debug_console;
    toggleServerModeFields();
  }
  document.getElementById("settingsDllBox").textContent = d.dll.message;

  const lanShareBox = document.getElementById("lanShareBox");
  if (lanShareBox) {
    const r = d.relay_port_range || [28100, 28200];
    const httpPort = d.backend_port || d.config.local_port || 28080;
    const nnPort = d.natneg_port || httpPort + 1;
    const eps = d.share_urls || [];
    if (!d.config.allow_lan) {
      lanShareBox.innerHTML = `<strong>Play with Friends (LAN / Radmin / ZeroTier):</strong> Enable <em>Allow LAN / VPN connections</em> and click Save to share this PC's address.<br><span class="muted">Ports used: <code>${httpPort}/TCP</code>, <code>${nnPort}/UDP</code>, and <code>${r[0]}-${r[1]}/UDP</code>.</span>`;
    } else if (!eps.length) {
      lanShareBox.innerHTML = `<strong>Server listening on 0.0.0.0:${httpPort}</strong> — no additional LAN/VPN IP detected.<br><span class="muted">Ports: <code>${httpPort}/TCP</code>, <code>${nnPort}/UDP</code>, <code>${r[0]}-${r[1]}/UDP</code>.</span>`;
    } else {
      const pills = eps
        .map(
          (ep) =>
            `<span class="room-code-pill" style="font-size:11.5px;margin:4px 6px 0 0;display:inline-block" title="Click to copy URL to share with your friend" onclick="copyText('${escapeHtml(ep.url)}')">${escapeHtml(ep.label)}: ${escapeHtml(ep.url)}</span>`
        )
        .join("");
      lanShareBox.innerHTML = `<div><strong>Share URLs for your friends (click to copy):</strong></div><div style="margin-top:4px">${pills}</div><div class="muted mt-4">Your friend pastes this URL in <em>Options &amp; Proxy → Remote Server</em>. Firewall ports: <code>${httpPort}/TCP</code>, <code>${nnPort}/UDP</code>, <code>${r[0]}-${r[1]}/UDP</code>.</div>`;
    }
  }
}

window.prefillLogin = (uname) => {
  document.getElementById("loginUser").value = uname;
  document.getElementById("loginPass").focus();
  toast(`Selected '${uname}'. Enter the password to sign in.`);
};

async function refreshLogs() {
  try {
    const lines = await invoke("get_logs");
    const box = document.getElementById("logBox");
    box.innerHTML = lines
      .slice(-120)
      .map((line) => {
        const cls =
          line.includes("MULTIPLAYER ->") ||
          line.includes("NATNEG ->") ||
          line.includes("RELAY ->") ||
          line.includes("SESSION ->") ||
          line.includes("INVITE ->")
            ? "log-line-mp"
            : line.includes("GAME ->")
            ? "log-line-game"
            : line.includes("ERROR") || line.includes("FAILED")
            ? "log-line-err"
            : "";
        return `<div class="${cls}">${escapeHtml(line)}</div>`;
      })
      .join("");
    box.scrollTop = box.scrollHeight;
  } catch (_) {}
}

// ---------------------------------------------------------------------------
// Toy Boxes (Authentic Gallery + Detail Pane)
// ---------------------------------------------------------------------------
function renderToyboxDetail() {
  const pane = document.getElementById("tbDetailPane");
  const tb = cachedToyboxes.find((x) => x.id === selectedToyboxId) || cachedToyboxes[0];
  if (!tb) {
    pane.innerHTML = `
      <div class="detail-eyebrow">TOY BOX DETAILS</div>
      <div class="muted">No Toy Boxes available. Use <strong>Submit to Disney</strong> inside the game or click <strong>+ Publish Toy Box</strong>!</div>`;
    return;
  }
  selectedToyboxId = tb.id;
  const mySwid = dashboard?.active_session?.user?.swid;
  const sizeLabel = tb.file_size > 0 ? `${(tb.file_size / 1024).toFixed(1)} KB (Playable)` : "Metadata Only";
  pane.innerHTML = `
    <div class="detail-eyebrow">SELECTED TOY BOX</div>
    <div style="font-size:17px;font-weight:900;color:#fff;line-height:1.25">${escapeHtml(tb.name)}</div>
    <div class="muted">Creator: <strong style="color:#ffd32a">${escapeHtml(tb.creator_display_name)}</strong></div>
    <div class="tb-tags">
      ${tb.is_featured ? `<span class="tag featured">★ Featured</span>` : ""}
      <span class="tag">${tb.is_public ? "Public" : "Private"}</span>
      <span class="tag">${sizeLabel}</span>
    </div>
    <p class="muted" style="color:#def0ff">${escapeHtml(tb.description || "No description.")}</p>
    <div class="tb-meta" style="margin-top:4px">
      <span>♥ ${tb.likes_count} likes</span>
      <span>⬇ ${tb.downloads_count} downloads</span>
    </div>
    <div style="display:flex;flex-direction:column;gap:8px;margin-top:6px">
      <button class="btn-select sm" onclick="onLikeToybox('${tb.id}')">♥ Like this Toy Box</button>
      ${
        tb.creator_swid === mySwid
          ? `<button class="btn-ghost danger sm" onclick="onDeleteToybox('${tb.id}')">Delete Toy Box</button>`
          : ""
      }
    </div>
  `;
}

window.selectToybox = (id) => {
  selectedToyboxId = id;
  document.querySelectorAll(".tb-card").forEach((c) => {
    c.classList.toggle("selected", c.dataset.id === id);
  });
  renderToyboxDetail();
};

async function loadToyboxes() {
  const search = document.getElementById("tbSearch").value;
  const sort = document.getElementById("tbSort").value;
  try {
    const items = await invoke("list_toyboxes", { filter: currentFilter, search, sort });
    cachedToyboxes = items;
    const grid = document.getElementById("toyboxGrid");
    if (!items.length) {
      grid.innerHTML = `<div class="empty-state">No Toy Boxes match this filter. Use <strong>Submit to Disney</strong> in-game or click <strong>+ Publish Toy Box</strong>!</div>`;
      renderToyboxDetail();
      return;
    }
    if (!items.some((x) => x.id === selectedToyboxId)) {
      selectedToyboxId = items[0].id;
    }
    grid.innerHTML = items
      .map(
        (tb) => `
      <div class="tb-card ${tb.id === selectedToyboxId ? "selected" : ""}" data-id="${tb.id}" onclick="selectToybox('${tb.id}')">
        <div class="tb-banner">
          <div class="tb-tags">
            ${tb.is_featured ? `<span class="tag featured">★ Featured</span>` : ""}
            <span class="tag">${tb.is_public ? "Public" : "Private"}</span>
          </div>
          <span class="tag">${tb.file_size > 0 ? `${(tb.file_size / 1024).toFixed(1)} KB` : "Meta"}</span>
        </div>
        <div class="tb-body">
          <div class="tb-title">${escapeHtml(tb.name)}</div>
          <div class="tb-desc">${escapeHtml(tb.description || "No description.")}</div>
          <div class="tb-meta">
            <span>by <strong>${escapeHtml(tb.creator_display_name)}</strong></span>
            <span>♥ ${tb.likes_count} • ⬇ ${tb.downloads_count}</span>
          </div>
        </div>
      </div>`
      )
      .join("");
    renderToyboxDetail();
  } catch (e) {
    toast(`Failed to load Toy Boxes: ${e}`, "error");
  }
}

window.onLikeToybox = async (id) => {
  try {
    await invoke("like_toybox", { id });
    loadToyboxes();
  } catch (e) {
    toast(`Failed to like: ${e}`, "error");
  }
};

window.onDeleteToybox = async (id) => {
  try {
    await invoke("delete_toybox", { id });
    toast("Toy Box deleted.");
    loadToyboxes();
    refreshDashboard();
  } catch (e) {
    toast(`Failed to delete: ${e}`, "error");
  }
};

// ---------------------------------------------------------------------------
// Friends (Live Online Status + 1-Click Invite to Toy Box)
// ---------------------------------------------------------------------------
async function loadFriends() {
  try {
    const [friends, clientsRes] = await Promise.all([
      invoke("list_friends"),
      invoke("list_online_clients").catch(() => ({ clients: [] })),
    ]);
    const onlineClients = clientsRes?.clients || [];
    cachedOnlineClients = onlineClients;

    const myUser = (dashboard?.active_session?.user?.username || "").toLowerCase();
    const myHostInst = onlineClients.find(
      (c) => c.username.toLowerCase() === myUser && c.in_world
    );
    const hintEl = document.getElementById("friendsInviteHint");
    if (hintEl) {
      if (myHostInst) {
        hintEl.innerHTML = `<strong>🟢 You are in a Toy Box (UDP :${myHostInst.udp_port}) — Ready to Invite!</strong> Click <strong>✉ Invite</strong> on any online friend below (or use <strong>Pause → Online/Multiplayer → Friends</strong> in-game).`;
      } else {
        hintEl.innerHTML = `<strong>1-Click Invites + In-Game Pause Menu:</strong> Launch the game and enter a Toy Box to invite friends directly (also works via the native <strong>Pause → Online/Multiplayer → Friends</strong> button inside the game!).`;
      }
    }

    const grid = document.getElementById("friendsGrid");
    if (!friends.length) {
      grid.innerHTML = `<div class="empty-state">You have no friends yet. Add the username of a friend connected to the same server (or launch Player2 in Solo Test Mode)!</div>`;
      return;
    }

    // Sort online friends first
    const enriched = friends.map((f) => {
      const live = onlineClients.find(
        (c) =>
          (f.swid && c.swid === f.swid) ||
          c.username.toLowerCase() === (f.username || "").toLowerCase() ||
          c.display_name.toLowerCase() === (f.display_name || "").toLowerCase()
      );
      return { f, live };
    });
    enriched.sort((a, b) => Number(Boolean(b.live)) - Number(Boolean(a.live)));

    grid.innerHTML = enriched
      .map(({ f, live }) => {
        const statusHtml = live
          ? live.in_world
            ? `<span class="pill ok" style="padding:2px 8px;font-size:11px"><span class="dot online"></span>Online • In Toy Box</span>`
            : `<span class="pill gold" style="padding:2px 8px;font-size:11px"><span class="dot warn"></span>Online • Main Menu</span>`
          : `<span class="pill" style="padding:2px 8px;font-size:11px;opacity:0.75"><span class="dot"></span>Offline</span>`;
        const inviteBtn = live
          ? `<button class="btn-gold xs" onclick="onInviteFriend('${escapeHtml(f.username)}', '${escapeHtml(f.display_name)}')">✉ Invite to Toy Box</button>`
          : `<button class="btn-ghost xs" onclick="onInviteFriend('${escapeHtml(f.username)}', '${escapeHtml(f.display_name)}')" title="Sends invite to your friend's app">✉ Invite</button>`;
        return `
      <div class="friend-card ${live ? "is-online" : ""}">
        <div class="avatar-hex">${initials(f.display_name)}</div>
        <div class="friend-info">
          <div style="font-weight:800;display:flex;align-items:center;gap:8px;flex-wrap:wrap">
            <span>${escapeHtml(f.display_name)}</span>
            ${statusHtml}
          </div>
          <div class="muted">@${escapeHtml(f.username)}</div>
        </div>
        <div class="friend-actions">
          ${inviteBtn}
          <button class="btn-ghost xs danger" onclick="onRemoveFriend('${escapeHtml(f.swid)}')">Remove</button>
        </div>
      </div>`;
      })
      .join("");
  } catch (e) {
    toast(`Failed to load friends: ${e}`, "error");
  }
}

window.onInviteFriend = async (username, displayName) => {
  try {
    const res = await invoke("send_game_invite", { toUsername: username });
    const inGame = res?.sent_to_game || 0;
    const code = res?.invite?.session_code || "";
    if (inGame > 0) {
      toast(`Invite sent to ${displayName}! Native popup opened inside their game (room ${code}).`, "ok");
    } else {
      toast(`Invite sent to ${displayName} (room ${code})! It will appear in their app once opened.`, "ok");
    }
    loadSessions();
    refreshLogs();
  } catch (e) {
    toast(`${e}`, "error");
  }
};

window.onRemoveFriend = async (swid) => {
  try {
    await invoke("remove_friend", { friendSwid: swid });
    toast("Friend removed.");
    loadFriends();
    refreshDashboard();
  } catch (e) {
    toast(`Error: ${e}`, "error");
  }
};

// ---------------------------------------------------------------------------
// Live Incoming Invite Popup + Native Pause Menu Action Listener
// ---------------------------------------------------------------------------
function renderIncomingInviteModal(inv) {
  const modal = document.getElementById("inviteReceivedModal");
  if (!modal) return;
  if (!inv) {
    currentIncomingInvite = null;
    modal.classList.add("hidden");
    return;
  }
  currentIncomingInvite = inv;
  document.getElementById("inviteModalCode").textContent = inv.session_code || "INVITE";
  document.getElementById("inviteModalHeadline").textContent =
    `${inv.from_display_name} invited ${inv.to_display_name} to join their Toy Box!`;
  document.getElementById("inviteModalSub").textContent =
    `Room "${inv.session_name}" (${inv.session_code}). Accept here in 1 click or directly from the native popup inside Disney Infinity 3.0 (or press F10)!`;
  modal.classList.remove("hidden");
}

async function pollInvitesAndActions() {
  try {
    const res = await invoke("poll_invites_and_actions");
    const actions = res?.ui_actions || [];
    for (const act of actions) {
      if (act.action === "open_invite_picker") {
        await invoke("bring_window_to_front").catch(() => {});
        switchTab("friends");
        loadFriends();
        toast(act.message || "Pick an online friend to invite to your Toy Box!", "ok");
      }
    }

    const invites = (res?.invites || []).filter((i) => !dismissedInviteIds.has(i.id));
    if (invites.length > 0) {
      const latest = invites[invites.length - 1];
      if (!currentIncomingInvite || currentIncomingInvite.id !== latest.id) {
        renderIncomingInviteModal(latest);
      }
    } else if (currentIncomingInvite) {
      // Invite was already accepted/declined from inside the game's native GameInvitePopup!
      renderIncomingInviteModal(null);
    }
  } catch (_) {}
}

// ---------------------------------------------------------------------------
// Sessions, Live Online Clients & Multiplayer NATNeg/Relay
// ---------------------------------------------------------------------------
async function loadOnlineClients() {
  try {
    const res = await invoke("list_online_clients");
    const clients = res?.clients || [];
    cachedOnlineClients = clients;

    const bar = document.getElementById("liveClientsBar");
    if (bar) {
      if (!clients.length) {
        bar.innerHTML = `<span class="muted">No Disney Infinity 3.0 windows are open in Online Mode. Use Solo Test Mode or <strong>Play Online</strong>!</span>`;
      } else {
        bar.innerHTML = clients
          .map((c) => {
            const cls = c.in_world ? "ok" : "gold";
            const dotCls = c.in_world ? "online" : "warn";
            const st = c.in_world
              ? `In Toy Box (UDP :${c.udp_port}) — Ready to Host`
              : "Main Menu — Ready to Join";
            return `<span class="pill ${cls}"><span class="dot ${dotCls}"></span><strong>${escapeHtml(c.display_name)} #${c.instance_id}</strong> • ${st}</span>`;
          })
          .join("");
      }
    }

    const sel = document.getElementById("selectJoinClient");
    if (sel) {
      const prev = sel.value;
      const opts = [`<option value="">Automatic (other online window)</option>`];
      for (const c of clients) {
        const val = `${c.username}#${c.instance_id}`;
        const tag = c.in_world ? `UDP :${c.udp_port}` : "Menu";
        opts.push(`<option value="${escapeHtml(val)}">${escapeHtml(c.display_name)} (Instance #${c.instance_id} • ${tag})</option>`);
      }
      sel.innerHTML = opts.join("");
      if (prev && [...sel.options].some((o) => o.value === prev)) {
        sel.value = prev;
      } else {
        // Auto-select Player2 or instance #2 if present
        const p2 = clients.find((c) => c.instance_id > 1 || c.username.toLowerCase() === "player2");
        if (p2) sel.value = `${p2.username}#${p2.instance_id}`;
      }
    }
  } catch (_) {}
}

function parseSelectedJoinClient() {
  const val = document.getElementById("selectJoinClient")?.value || "";
  if (!val) return { clientUsername: null, clientInstance: null };
  const [u, inst] = val.split("#");
  return {
    clientUsername: u || null,
    clientInstance: inst ? Number(inst) : null,
  };
}

async function doJoinSessionCode(code, forceModpack = false, overrideClient = null) {
  const relayMode = document.getElementById("selectRelayMode")?.value || "auto";
  const picked = overrideClient || parseSelectedJoinClient();
  try {
    const res = await invoke("join_session_by_code", {
      code,
      clientUsername: picked.clientUsername,
      clientInstance: picked.clientInstance,
      relayMode,
      forceModpack,
    });
    toast(
      `Connection triggered! '${res.client}' joining '${res.host}' (${res.mode}, cookie ${res.cookie}).`,
      "ok"
    );
    loadSessions();
    refreshLogs();
  } catch (e) {
    toast(`${e}`, "error");
  }
}

window.onJoinSession = (code, forceModpack = false) => doJoinSessionCode(code, forceModpack);

window.onToggleLockSession = async (id) => {
  try {
    const room = await invoke("toggle_session_lock", { id });
    toast(room.is_locked ? `Session ${room.code} locked.` : `Session ${room.code} unlocked.`);
    loadSessions();
    refreshLogs();
  } catch (e) {
    toast(`${e}`, "error");
  }
};

async function loadSessions() {
  try {
    const rooms = await invoke("list_sessions");
    cachedSessions = rooms;
    const list = document.getElementById("sessionsList");
    const myHash = dashboard?.modpack_hash || "";
    const mySwid = dashboard?.active_session?.user?.swid;
    if (!rooms.length) {
      list.innerHTML = `<div class="empty-state">No active sessions right now. Create a session above to generate an invite code!</div>`;
      return;
    }
    list.innerHTML = rooms
      .map((r) => {
        const sameModpack = !r.modpack_hash || r.modpack_hash === myHash;
        const isMine = r.host_swid === mySwid;
        return `
      <div class="session-row">
        <div>
          <div style="font-weight:800;font-size:14.5px">
            ${r.is_locked ? "🔒 " : ""}${escapeHtml(r.name)}
          </div>
          <div class="muted">
            Host: <strong style="color:#ffd32a">${escapeHtml(r.host_name)}</strong>
            • ${r.current_players}/${r.max_players} players
            • ${r.is_private ? "Private" : "Public"}
            ${r.is_locked ? "• <strong>Locked</strong>" : ""}
          </div>
        </div>
        <div class="form-row" style="flex-wrap:wrap;justify-content:flex-end">
          <span class="pill ${sameModpack ? "ok" : "warn"}">${
            sameModpack ? "✓ Modpack" : `⚠ ${escapeHtml(r.modpack_hash)}`
          }</span>
          <span class="room-code-pill" title="Click to copy code" onclick="copyText('${escapeHtml(r.code)}')">${escapeHtml(r.code)}</span>
          ${
            !r.is_locked
              ? `<button class="btn-select xs" onclick="onJoinSession('${escapeHtml(r.code)}', false)">⚡ Join</button>`
              : ""
          }
          ${
            isMine
              ? `<button class="btn-ghost xs" onclick="onToggleLockSession('${r.id}')">${r.is_locked ? "🔓 Unlock" : "🔒 Lock"}</button>
                 <button class="btn-ghost xs danger" onclick="onDeleteSession('${r.id}')">Close</button>`
              : ""
          }
        </div>
      </div>`;
      })
      .join("");
  } catch (e) {
    toast(`Failed to list sessions: ${e}`, "error");
  }
}

window.onDeleteSession = async (id) => {
  try {
    await invoke("delete_session", { id });
    toast("Session closed.");
    loadSessions();
    refreshDashboard();
  } catch (e) {
    toast(`Error: ${e}`, "error");
  }
};

window.copyText = async (txt) => {
  try {
    await navigator.clipboard.writeText(txt);
    toast(`Copied: ${txt}`);
  } catch (_) {
    toast(`Code: ${txt}`);
  }
};

function toggleServerModeFields() {
  const mode = document.getElementById("cfgServerMode").value;
  document.getElementById("localServerOptions").classList.toggle("hidden", mode === "remote");
  document.getElementById("remoteServerOptions").classList.toggle("hidden", mode !== "remote");
}

// ---------------------------------------------------------------------------
// Wire Events
// ---------------------------------------------------------------------------
document.addEventListener("DOMContentLoaded", () => {
  initSparks();

  // Backdrop Theme Switcher (Toy Box Hub vs Space 3.0)
  const stage = document.getElementById("di3Stage");
  const btnTheme = document.getElementById("btnThemeSwitch");
  const applyTheme = (cosmic) => {
    stage.classList.toggle("theme-cosmic", cosmic);
    btnTheme.textContent = cosmic ? "Backdrop: Space 3.0" : "Backdrop: Toy Box Hub";
    localStorage.setItem("ior_theme_cosmic", cosmic ? "1" : "0");
  };
  applyTheme(localStorage.getItem("ior_theme_cosmic") === "1");
  btnTheme.addEventListener("click", () => applyTheme(!stage.classList.contains("theme-cosmic")));

  document.querySelectorAll(".nav-item").forEach((btn) => {
    btn.addEventListener("click", () => switchTab(btn.dataset.tab));
  });

  // Portal actions
  document.getElementById("btnLaunchOnline").addEventListener("click", async () => {
    try {
      const pid = await invoke("launch_game_online");
      toast(`Disney Infinity 3.0 launched in Online Mode (PID ${pid})!`);
      refreshDashboard();
      refreshLogs();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  const handleInstallDll = async () => {
    try {
      const st = await invoke("install_proxy_dll");
      toast(st.message);
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  };
  const handleRestoreDll = async () => {
    try {
      const st = await invoke("uninstall_proxy_dll");
      toast(st.message);
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  };

  document.getElementById("btnQuickInstallDll").addEventListener("click", handleInstallDll);
  document.getElementById("btnQuickRestoreDll").addEventListener("click", handleRestoreDll);
  document.getElementById("btnSettingsInstallDll").addEventListener("click", handleInstallDll);
  document.getElementById("btnSettingsRestoreDll").addEventListener("click", handleRestoreDll);
  document.getElementById("btnRefreshLogs").addEventListener("click", refreshLogs);

  // Toy Box filters & modal
  document.querySelectorAll("#tbFilterGroup .chip").forEach((c) => {
    c.addEventListener("click", () => {
      document.querySelectorAll("#tbFilterGroup .chip").forEach((x) => x.classList.remove("active"));
      c.classList.add("active");
      currentFilter = c.dataset.filter;
      loadToyboxes();
    });
  });
  document.getElementById("tbSearch").addEventListener("input", loadToyboxes);
  document.getElementById("tbSort").addEventListener("change", loadToyboxes);

  const modal = document.getElementById("publishModal");
  document.getElementById("btnOpenPublishModal").addEventListener("click", () => modal.classList.remove("hidden"));
  document.getElementById("btnClosePublishModal").addEventListener("click", () => modal.classList.add("hidden"));
  document.getElementById("btnCancelPublish").addEventListener("click", () => modal.classList.add("hidden"));

  document.getElementById("btnPickBin").addEventListener("click", async () => {
    const p = await invoke("pick_file", { title: "Choose Toy Box File", extLabel: "Toy Box Files", exts: ["json", "bin", "sav", "*"] });
    if (p) document.getElementById("pubBinPath").value = p;
  });
  document.getElementById("btnPickImg").addEventListener("click", async () => {
    const p = await invoke("pick_file", { title: "Choose PNG/DDS Poster", extLabel: "Images", exts: ["png", "dds", "jpg", "jpeg"] });
    if (p) document.getElementById("pubImgPath").value = p;
  });
  document.getElementById("btnConfirmPublish").addEventListener("click", async () => {
    try {
      await invoke("publish_toybox", {
        name: document.getElementById("pubName").value,
        description: document.getElementById("pubDesc").value,
        isPublic: document.getElementById("pubPublic").checked,
        isFeatured: document.getElementById("pubFeatured").checked,
        binaryFilePath: document.getElementById("pubBinPath").value || null,
        screenshotFilePath: document.getElementById("pubImgPath").value || null,
      });
      modal.classList.add("hidden");
      document.getElementById("pubName").value = "";
      document.getElementById("pubDesc").value = "";
      document.getElementById("pubBinPath").value = "";
      document.getElementById("pubImgPath").value = "";
      toast("Toy Box published! It is now visible in-game under Disney's Toy Boxes.");
      loadToyboxes();
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  // Friends
  document.getElementById("btnCopyUsername").addEventListener("click", () => {
    const u = dashboard?.active_session?.user?.username;
    if (u) copyText(u);
  });
  document.getElementById("btnAddFriend").addEventListener("click", async () => {
    const inp = document.getElementById("inputFriendUsername");
    if (!inp.value.trim()) return;
    try {
      const f = await invoke("add_friend", { friendUsername: inp.value.trim() });
      inp.value = "";
      toast(`${f.display_name} added to your friends!`);
      loadFriends();
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  // Sessions & Solo 2-Instance Controls
  document.getElementById("btnRefreshClients").addEventListener("click", loadOnlineClients);

  document.getElementById("btnSoloSlot1").addEventListener("click", async () => {
    try {
      const pid = await invoke("launch_solo_test_instance", { slot: 1 });
      toast(`Host launched on the left half (PID ${pid})! Enter any Toy Box.`);
      refreshDashboard();
      refreshLogs();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  document.getElementById("btnSoloSlot2").addEventListener("click", async () => {
    try {
      const pid = await invoke("launch_solo_test_instance", { slot: 2 });
      toast(`Player2 launched on the right half with isolated saves (PID ${pid})!`);
      refreshDashboard();
      refreshLogs();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  document.getElementById("btnSoloQuickJoin").addEventListener("click", async () => {
    try {
      await loadSessions();
      await loadOnlineClients();
      let targetRoom = cachedSessions.find((r) => !r.is_locked);
      if (!targetRoom) {
        const hostName = dashboard?.active_session?.user?.display_name || "Host";
        targetRoom = await invoke("create_session", {
          name: `${hostName}'s Solo Test`,
          hostAddr: "",
          maxPlayers: 4,
          isPrivate: true,
        });
        toast(`Quick session created: ${targetRoom.code}`);
      }
      const p2 = cachedOnlineClients.find(
        (c) => c.instance_id > 1 || c.username.toLowerCase() === "player2"
      );
      await doJoinSessionCode(
        targetRoom.code,
        false,
        p2 ? { clientUsername: p2.username, clientInstance: p2.instance_id } : null
      );
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  document.getElementById("btnCreateSession").addEventListener("click", async () => {
    try {
      const room = await invoke("create_session", {
        name: document.getElementById("sessName").value,
        hostAddr: document.getElementById("sessHostAddr").value,
        maxPlayers: Number(document.getElementById("sessMaxPlayers").value),
        isPrivate: document.getElementById("sessPrivate").checked,
      });
      document.getElementById("sessName").value = "";
      toast(`Session created! Invite code: ${room.code}`);
      loadSessions();
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  document.getElementById("btnFindSession").addEventListener("click", async () => {
    const code = document.getElementById("inputJoinCode").value.trim().toUpperCase();
    const box = document.getElementById("foundSessionBox");
    if (!code) return;
    try {
      const r = await invoke("find_session_by_code", { code });
      const myHash = dashboard?.modpack_hash || "";
      const match = !r.modpack_hash || r.modpack_hash === myHash;
      box.classList.remove("hidden");
      box.innerHTML = `
        <div style="font-weight:800;font-size:14.5px">
          ${r.is_locked ? "🔒 " : ""}${escapeHtml(r.name)}
          <span class="room-code-pill" style="margin-left:8px" onclick="copyText('${escapeHtml(r.code)}')">${escapeHtml(r.code)}</span>
        </div>
        <div class="muted mt-4">Host: <strong style="color:#ffd32a">${escapeHtml(r.host_name)}</strong> • ${r.current_players}/${r.max_players} players ${r.is_locked ? "• <strong>Locked</strong>" : ""}</div>
        <div class="mt-8"><span class="pill ${match ? "ok" : "warn"}">${
          match ? "✓ Modpack 100% compatible with host" : `⚠ Warning: Host Modpack (${escapeHtml(r.modpack_hash)}) differs from yours (${escapeHtml(myHash)})`
        }</span></div>
        <div class="form-row mt-12">
          ${
            r.is_locked
              ? `<span class="muted">This room is locked by the host.</span>`
              : match
              ? `<button class="btn-select sm" onclick="onJoinSession('${escapeHtml(r.code)}', false)">⚡ Join Session Now</button>`
              : `<button class="btn-gold sm" onclick="onJoinSession('${escapeHtml(r.code)}', true)">⚠ Force Join Anyway</button>`
          }
        </div>`;
    } catch (e) {
      box.classList.add("hidden");
      toast(`${e}`, "error");
    }
  });
  document.getElementById("btnRefreshSessions").addEventListener("click", () => {
    loadOnlineClients();
    loadSessions();
  });

  // Account
  document.getElementById("subtabLoginBtn").addEventListener("click", () => {
    document.getElementById("subtabLoginBtn").classList.add("active");
    document.getElementById("subtabRegisterBtn").classList.remove("active");
    document.getElementById("formLogin").classList.remove("hidden");
    document.getElementById("formRegister").classList.add("hidden");
  });
  document.getElementById("subtabRegisterBtn").addEventListener("click", () => {
    document.getElementById("subtabRegisterBtn").classList.add("active");
    document.getElementById("subtabLoginBtn").classList.remove("active");
    document.getElementById("formRegister").classList.remove("hidden");
    document.getElementById("formLogin").classList.add("hidden");
  });
  document.getElementById("btnDoLogin").addEventListener("click", async () => {
    try {
      const sess = await invoke("login_account", {
        username: document.getElementById("loginUser").value,
        password: document.getElementById("loginPass").value,
      });
      document.getElementById("loginPass").value = "";
      toast(`Signed in as ${sess.user.display_name}!`);
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });
  document.getElementById("btnDoRegister").addEventListener("click", async () => {
    try {
      const sess = await invoke("register_account", {
        username: document.getElementById("regUser").value,
        displayName: document.getElementById("regDisplay").value,
        password: document.getElementById("regPass").value,
        email: document.getElementById("regEmail").value,
      });
      document.getElementById("regPass").value = "";
      toast(`Account '${sess.user.display_name}' created and activated!`);
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });
  document.getElementById("btnUpdateDisplayName").addEventListener("click", async () => {
    const n = document.getElementById("inputNewDisplayName").value.trim();
    if (!n) return;
    try {
      await invoke("update_display_name", { newName: n });
      document.getElementById("inputNewDisplayName").value = "";
      toast("Display name updated!");
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  // Settings
  document.getElementById("cfgServerMode").addEventListener("change", toggleServerModeFields);
  document.getElementById("btnPickGameDir").addEventListener("click", async () => {
    const dir = await invoke("pick_game_folder");
    if (dir) document.getElementById("cfgGameDir").value = dir;
  });
  document.getElementById("btnSaveSettings").addEventListener("click", async () => {
    try {
      const newConfig = {
        game_dir: document.getElementById("cfgGameDir").value.trim(),
        server_mode: document.getElementById("cfgServerMode").value,
        local_port: Number(document.getElementById("cfgLocalPort").value) || 28080,
        allow_lan: document.getElementById("cfgAllowLan").checked,
        public_host: document.getElementById("cfgPublicHost")?.value.trim() || "",
        remote_url: document.getElementById("cfgRemoteUrl").value.trim(),
        display_mode: document.getElementById("cfgDisplayMode")?.value || "borderless",
        auto_login: document.getElementById("cfgAutoLogin").checked,
        unlock_all_toys: document.getElementById("cfgUnlockAllToys")?.checked || false,
        playset_multiplayer: document.getElementById("cfgPlaysetMp")?.checked || false,
        debug_console: document.getElementById("cfgDebugConsole").checked,
        active_username: dashboard?.active_session?.user?.username || "Player1",
      };
      await invoke("save_settings", { newConfig });
      toast("Settings saved and server/bridge updated!");
      refreshDashboard();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  // Incoming Invite Modal Accept / Decline
  document.getElementById("btnAcceptIncomingInvite")?.addEventListener("click", async () => {
    const inv = currentIncomingInvite;
    if (!inv) return;
    dismissedInviteIds.add(inv.id);
    renderIncomingInviteModal(null);
    const relayMode = document.getElementById("selectRelayMode")?.value || "auto";
    try {
      const res = await invoke("accept_game_invite", {
        inviteId: inv.id,
        clientUsername: inv.to_username,
        clientInstance: null,
        relayMode,
      });
      toast(`Invite accepted! '${res.client}' joining '${res.host}'s Toy Box (${res.mode}).`, "ok");
      loadSessions();
      refreshLogs();
    } catch (e) {
      dismissedInviteIds.delete(inv.id);
      toast(`${e}`, "error");
    }
  });
  document.getElementById("btnDeclineIncomingInvite")?.addEventListener("click", async () => {
    const inv = currentIncomingInvite;
    if (!inv) return;
    dismissedInviteIds.add(inv.id);
    renderIncomingInviteModal(null);
    try {
      await invoke("decline_game_invite", { inviteId: inv.id });
      toast("Invite declined.");
      refreshLogs();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  // Infinity Base Quick Controls
  const pushBaseSettings = async () => {
    const removalMode = document.getElementById("baseRemovalMode")?.value || "authentic";
    const ledsEnabled = !!document.getElementById("baseLedsEnabled")?.checked;
    const ledBrightness = Number(document.getElementById("baseLedBrightness")?.value ?? 100);
    const val = document.getElementById("baseBrightnessVal");
    if (val) val.textContent = `${ledBrightness}%`;
    try {
      await invoke("set_base_settings", { removalMode, ledsEnabled, ledBrightness });
    } catch (e) {
      toast(`${e}`, "error");
    }
  };
  document.getElementById("baseRemovalMode")?.addEventListener("change", pushBaseSettings);
  document.getElementById("baseLedsEnabled")?.addEventListener("change", pushBaseSettings);
  document.getElementById("baseLedBrightness")?.addEventListener("input", pushBaseSettings);
  document.getElementById("btnBaseTestLeds")?.addEventListener("click", async () => {
    try {
      await invoke("test_base_leds");
      toast("LED test sent (Hex=Gold, P1=Blue, P2=Green)!");
      refreshBaseStatus();
    } catch (e) {
      toast(`${e}`, "error");
    }
  });
  document.getElementById("btnBaseRescan")?.addEventListener("click", async () => {
    try {
      await invoke("rescan_base");
      toast("Rescanning physical base...");
      setTimeout(refreshBaseStatus, 250);
    } catch (e) {
      toast(`${e}`, "error");
    }
  });

  // Initial load & polling
  refreshDashboard();
  refreshBaseStatus();
  refreshLogs();
  pollInvitesAndActions();
  setInterval(pollInvitesAndActions, 1500);
  setInterval(() => {
    if (activeTab === "base") {
      refreshBaseStatus();
    }
  }, 600);
  setInterval(() => {
    refreshDashboard();
    refreshBaseStatus();
    refreshLogs();
    if (activeTab === "friends") {
      loadFriends();
    }
    if (activeTab === "sessions") {
      loadOnlineClients();
      loadSessions();
    }
  }, 2500);
});
