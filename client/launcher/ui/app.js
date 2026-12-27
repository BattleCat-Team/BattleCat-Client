"use strict";

const { invoke } = window.__TAURI__.core;
const { listen } = window.__TAURI__.event;

const element = (id) => document.getElementById(id);
const ui = {
  featuredServers: element("featured-servers"),
  featuredGroup: element("featured-group"),
  featuredApply: element("featured-apply"),
  featuredInfoDialog: element("featured-info-dialog"),
  featuredInfoDiscord: element("featured-info-discord"),
  featuredInfoClose: element("featured-info-close"),
  customGroup: element("custom-group"),
  servers: element("servers"),
  view: element("view"),
  notice: element("notice"),
  play: element("play"),
  playLabel: element("play-label"),
  playP2p: element("play-p2p"),
  running: element("running"),
  social: element("social"),
  socialDialog: element("social-dialog"),
  socialSearch: element("social-search"),
  socialResults: element("social-results"),
  socialState: element("social-state"),
  socialNotice: element("social-notice"),
  addDialog: element("add-dialog"),
  check: element("check"),
  confirm: element("confirm"),
  addNotice: element("add-notice"),
  serverDialog: element("server-dialog"),
  rename: element("rename"),
  remove: element("remove"),
  changePassword: element("change-password"),
  serverNotice: element("server-notice"),
  settingsDialog: element("settings-dialog"),
  multiple: element("multiple"),
  hosting: element("hosting"),
  inputFix: element("input-fix"),
  mapData: element("map-data"),
  settingsNotice: element("settings-notice"),
  usernameDialog: element("username-dialog"),
  usernameForm: element("username-form"),
  usernameNotice: element("username-notice"),
};

const calm = matchMedia("(prefers-reduced-motion: reduce)");

const MODES = { open: "Free profiles", accounts: "Account required", discord: "Discord required" };

let overview = null;
const probes = new Map();
let starting = false;
let running = 0;
let checked = null;
let update = { state: "checking" };

function say(target, text, error = false) {
  const appearing = !target.textContent && text;
  target.textContent = text ?? "";
  target.classList.toggle("error", error);
  if (appearing && !calm.matches) {
    target.animate([{ opacity: 0, transform: "translateY(4px)" }, { opacity: 1, transform: "none" }], { duration: 220, easing: "ease-out" });
  }
}

function show(dialog) {
  dialog.classList.remove("closing");
  dialog.showModal();
}

function dismiss(dialog) {
  if (!dialog.open || dialog.classList.contains("closing")) return;
  if (calm.matches) { dialog.close(); return; }
  dialog.classList.add("closing");
  setTimeout(() => {
    dialog.classList.remove("closing");
    dialog.close();
  }, 160);
}

document.querySelectorAll("dialog").forEach((dialog) => {
  dialog.addEventListener("cancel", (event) => { event.preventDefault(); dismiss(dialog); });
  dialog.querySelector(".dialog-head").addEventListener("submit", (event) => { event.preventDefault(); dismiss(dialog); });
  dialog.addEventListener("mousedown", (event) => {
    if (event.target !== dialog) return;
    const box = dialog.getBoundingClientRect();
    const inside = event.clientX >= box.left && event.clientX <= box.right && event.clientY >= box.top && event.clientY <= box.bottom;
    if (!inside) dismiss(dialog);
  });
});

function clone(template) {
  return element(template).content.cloneNode(true);
}

function part(root, kind, name) {
  return root.querySelector(`[data-${kind}="${name}"]`);
}

async function busy(form, action) {
  const controls = form.querySelectorAll("input, button");
  controls.forEach((control) => { control.disabled = true; });
  try { return await action(); }
  finally { controls.forEach((control) => { control.disabled = false; }); }
}

function selected() {
  return overview.servers.find(({ address }) => address === overview.selected);
}

function describe(entry) {
  if (!entry || entry.checking) return ["checking", "Checking…"];
  if (entry.failure) return entry.failure.identityChanged ? ["changed", "Identity changed"] : ["offline", "Offline"];
  if (!entry.probe.supported) return ["version", "Other game version"];
  return ["online", MODES[entry.probe.mode]];
}

const items = new Map();

function formatPing(ms) {
  if (typeof ms !== "number" || !Number.isFinite(ms)) return null;
  return ms < 1 ? "<1 ms" : `${ms} ms`;
}

function pingQuality(ms) {
  if (typeof ms !== "number" || !Number.isFinite(ms)) return "";
  if (ms <= 75) return "good";
  if (ms <= 140) return "fair";
  return "poor";
}

function renderList() {
  const known = new Set(overview.servers.map(({ address }) => address));
  for (const [address, item] of items) {
    if (!known.has(address)) { item.remove(); items.delete(address); }
  }
  const featuredList = overview.servers.filter((server) => server.featured);
  const customList = overview.servers.filter((server) => !server.featured);
  ui.featuredGroup.hidden = featuredList.length === 0;
  ui.customGroup.hidden = customList.length === 0;

  const populate = (container, list) => {
    list.forEach((server, index) => {
      const { name, address, featured, official, region } = server;
      let item = items.get(address);
      if (!item) {
        item = document.createElement("li");
        item.setAttribute("role", "option");
        item.innerHTML = '<span class="row-head"><span class="name"></span><span class="pill" hidden></span></span><span class="meta"><span class="dot"></span><span class="meta-label"></span><span class="ping" hidden></span></span>';
        item.addEventListener("click", () => select(address));
        items.set(address, item);
      }
      const entry = probes.get(address);
      const [state, meta] = describe(entry);
      item.setAttribute("aria-selected", String(address === overview.selected));
      item.dataset.official = String(Boolean(official));
      item.querySelector(".name").textContent = name;
      const pill = item.querySelector(".pill");
      if (featured) {
        pill.hidden = false;
        pill.textContent = official ? "Official" : "Trusted";
        pill.className = `pill ${official ? "official" : "trusted"}`;
      } else {
        pill.hidden = true;
      }
      item.querySelector(".dot").dataset.state = state;
      const metaText = region ? `${region} · ${meta}` : meta;
      item.querySelector(".meta-label").textContent = metaText;
      const pingEl = item.querySelector(".ping");
      const pingText = formatPing(entry?.probe?.pingMs);
      if (pingText) {
        pingEl.hidden = false;
        pingEl.textContent = pingText;
        pingEl.dataset.quality = pingQuality(entry.probe.pingMs);
      } else {
        pingEl.hidden = true;
      }
      if (container.children[index] !== item) container.insertBefore(item, container.children[index] ?? null);
    });
  };

  populate(ui.featuredServers, featuredList);
  populate(ui.servers, customList);
}

let slot = null;
let shown = null;

function detail(list, label, value) {
  if (!value) return;
  const term = document.createElement("dt");
  term.textContent = label;
  const description = document.createElement("dd");
  description.textContent = value;
  list.append(term, description);
  return description;
}

const clientRelease = () => update.version ? `Release ${update.version}` : "Unknown";

function formatPlayers(capacity) {
  if (!capacity) return null;
  const { active, maxPlayers, queueLength } = capacity;
  if (maxPlayers === 0) return active ? `${active} online · Maintenance` : "Maintenance";
  if (maxPlayers > 0) {
    const base = `${active} / ${maxPlayers}`;
    return queueLength > 0 ? `${base} (${queueLength} queued)` : base;
  }
  return active === 1 ? "1 online" : `${active} online`;
}

function makeChip(text, kind = "") {
  const chip = document.createElement("span");
  chip.className = kind ? `sync-chip ${kind}` : "sync-chip";
  chip.textContent = text;
  return chip;
}

function makeLinkButton(label, url, className = "") {
  const button = document.createElement("button");
  button.type = "button";
  if (className) button.className = className;
  button.textContent = label;
  button.addEventListener("click", async () => {
    try { await invoke("open_external_url", { url }); }
    catch (failure) { say(ui.notice, failure.message, true); }
  });
  return button;
}

function regionsOf(server, probe) {
  const extPings = probe?.extensionPings || {};
  const onlineRegions = (probe?.extensions?.regions || []).filter((r) => r.online);
  const ping = (region) => extPings[region.id] ?? Infinity;
  const bestRegion = [...onlineRegions].sort((a, b) => ping(a) - ping(b))[0] ?? null;
  const activeRegion = onlineRegions.find((r) => r.id === server.preferredRegion) ?? bestRegion;
  return { extPings, onlineRegions, bestRegion, activeRegion };
}

function regionText(server, { onlineRegions, activeRegion }) {
  if (onlineRegions.length < 2) return server.region;
  return server.preferredRegion ? activeRegion.label : `Auto (${activeRegion.label})`;
}

function fillRegionMenu(panel, server, probe) {
  const { extPings, onlineRegions, bestRegion } = regionsOf(server, probe);
  panel.hidden = onlineRegions.length < 2;
  if (panel.hidden) return;
  const select = part(panel, "action", "region");
  const withPing = (region) => [region.label, formatPing(extPings[region.id])].filter(Boolean).join(" · ");
  select.replaceChildren(new Option(`Auto (closest — ${withPing(bestRegion)})`, ""),
    ...onlineRegions.map((region) => new Option(withPing(region), region.id)));
  select.value = onlineRegions.some((r) => r.id === server.preferredRegion) ? server.preferredRegion : "";
}

function renderView() {
  const server = selected();
  const entry = probes.get(server.address);
  const [state, meta] = describe(entry);
  const head = clone("server-head");
  part(head, "field", "name").textContent = server.name;
  part(head, "field", "address").textContent = server.address.replace(/^https:\/\//, "");
  part(head, "field", "status").dataset.state = state;
  part(head, "field", "status").querySelector(".dot").dataset.state = state;
  const featuredBadge = part(head, "field", "featured-badge");
  if (server.featured) {
    featuredBadge.hidden = false;
    featuredBadge.textContent = server.official ? "Official" : "Featured Community";
    featuredBadge.className = `badge ${server.official ? "official" : "trusted"}`;
  }
  const regionBadge = part(head, "field", "region-badge");
  if (server.region) {
    regionBadge.hidden = false;
    regionBadge.textContent = server.region;
  }
  const playersText = entry?.probe ? formatPlayers(entry.probe.capacity) : null;
  const status = state === "online" ? (playersText ? `Online · ${playersText}` : "Online") : meta;
  part(head, "field", "status-text").textContent = status;
  const settingsBtn = part(head, "action", "settings");
  const canEditServer = !server.featured || (entry?.probe?.mode === "accounts" && entry?.probe?.user);
  settingsBtn.hidden = !canEditServer;
  settingsBtn.addEventListener("click", openServerSettings);
  const body = clone("server-body");
  slot = part(body, "field", "account");

  // About / Featured server info, links, and live federation sync badges.
  const aboutPanel = part(body, "field", "about-panel");
  const descriptionEl = part(body, "field", "description");
  const syncBadgesEl = part(body, "field", "sync-badges");
  const outdatedEl = part(body, "field", "outdated-warning");
  const linksEl = part(body, "field", "server-links");
  const discordUrl = server.discordUrl || entry?.probe?.discordUrl || null;
  const websiteUrl = server.websiteUrl || entry?.probe?.githubUrl || null;
  const fed = entry?.probe?.federation || null;
  let showAbout = false;
  if (server.description) {
    descriptionEl.textContent = server.description;
    descriptionEl.hidden = false;
    showAbout = true;
  }
  if (fed && (fed.role === "central" || fed.role === "node")) {
    const chips = [];
    if (fed.role === "central") {
      chips.push(makeChip("Official Hub", "active"));
      chips.push(makeChip("Central Discord Auth", "core"));
      if (fed.antiCheat) chips.push(makeChip("Central Anti-Cheat", "core"));
    } else {
      chips.push(makeChip("Central Discord Auth", "core"));
      if (fed.antiCheat) chips.push(makeChip("Central Anti-Cheat", "core"));
      if (fed.centralBans) chips.push(makeChip("Central Bans", "core"));
      chips.push(makeChip(fed.sync?.progression ? "Official Progression" : "Local Progression", fed.sync?.progression ? "active" : ""));
      chips.push(makeChip(fed.sync?.playlists ? "Official Playlists" : "Custom Playlists", fed.sync?.playlists ? "active" : ""));
      chips.push(makeChip(fed.sync?.friends ? "Synced Friends" : "Local Friends", fed.sync?.friends ? "active" : ""));
    }
    syncBadgesEl.replaceChildren(...chips);
    syncBadgesEl.hidden = false;
    showAbout = true;
    if (fed.outdated) {
      outdatedEl.hidden = false;
    }
  }
  const linkButtons = [];
  if (discordUrl) linkButtons.push(makeLinkButton("Join Discord", discordUrl, "discord-link"));
  if (websiteUrl) linkButtons.push(makeLinkButton(server.websiteUrl ? "Website" : "GitHub", websiteUrl));
  if (linkButtons.length) {
    linksEl.replaceChildren(...linkButtons);
    linksEl.hidden = false;
    showAbout = true;
  }
  aboutPanel.hidden = !showAbout;

  const { extPings, onlineRegions, activeRegion } = regionsOf(server, entry?.probe);
  const effectivePing = activeRegion && typeof extPings[activeRegion.id] === "number"
    ? extPings[activeRegion.id]
    : entry?.probe?.pingMs;

  const details = part(body, "field", "details");
  detail(details, "Status", state === "online" ? "Online" : meta);
  if (playersText) detail(details, "Players", playersText).id = "player-count";
  const pingText = formatPing(effectivePing);
  if (pingText) {
    const cell = detail(details, "Ping", pingText);
    cell.id = "server-ping";
    cell.className = "ping";
    cell.dataset.quality = pingQuality(effectivePing);
  }
  detail(details, "Address", server.address.replace(/^https:\/\//, ""));
  const region = regionText(server, { onlineRegions, activeRegion });
  if (region) detail(details, "Region", region).id = "server-region";
  if (entry?.probe) {
    detail(details, "Access", MODES[entry.probe.mode]);
    if (entry.probe.mode === "accounts") detail(details, "Registration", entry.probe.registration ? "Open" : "Closed");
    const h = entry.probe.hosting;
    if (h) detail(details, "Hosting", h.dedicated && h.p2p ? "Dedicated & P2P" : h.p2p ? "Peer-to-peer" : "Dedicated");
    if (fed?.role === "node") {
      detail(details, "Progression", fed.sync?.progression ? "Synced with Official" : fed.outdated ? "Paused (update required)" : "Server-specific");
    }
    detail(details, "Game version", entry.probe.supported ? "Supported" : "Not supported");
  }
  detail(details, "Client", clientRelease()).id = "client-release";
  detail(details, "Launcher", overview.version);

  const regionPanel = part(body, "field", "region-panel");
  fillRegionMenu(regionPanel, server, entry?.probe);
  const regionSelect = part(regionPanel, "action", "region");
  regionSelect.addEventListener("change", async () => {
    try {
      overview = await invoke("set_server_region", { address: server.address, region: regionSelect.value || null });
      say(ui.notice, "");
      renderView();
    } catch (failure) {
      say(ui.notice, failure.message, true);
    }
  });

  const p2pPanel = part(body, "field", "p2p-panel");
  const p2pToggle = part(body, "field", "p2p-toggle");
  const p2pWarning = part(body, "field", "p2p-warning");
  const hasP2p = Boolean(entry?.probe?.hosting?.p2p);
  const isHybrid = Boolean(entry?.probe?.hosting?.dedicated && entry?.probe?.hosting?.p2p);
  p2pPanel.hidden = !hasP2p;
  p2pToggle.hidden = !isHybrid;
  if (hasP2p) {
    p2pWarning.textContent = isHybrid
      ? "Privacy notice: Peer-to-peer connects directly to the match host, exposing your IP address to other players in the match. While off, you play on dedicated servers and never host."
      : "Privacy notice: This server uses peer-to-peer matches, which expose your IP address to other players in the match. Use a VPN if you want to keep your IP private.";
  }
  if (isHybrid) {
    const input = part(p2pToggle, "action", "p2p");
    input.checked = Boolean(server.preferP2p);
    input.addEventListener("change", async () => {
      try {
        overview = await invoke("set_server_p2p", { address: server.address, enabled: input.checked });
        if (input.checked && queued) await leaveQueue();
        say(ui.notice, "");
      } catch (failure) {
        input.checked = Boolean(selected().preferP2p);
        say(ui.notice, failure.message, true);
      }
      updatePlay();
    });
  }
  ui.view.replaceChildren(head, body);
  ui.view.classList.toggle("enter", shown !== server.address);
  shown = server.address;
  if (!entry || entry.checking) {
    slot.append(clone("checking-view"));
  } else if (entry.failure) {
    renderFailure(server.address, entry.failure);
  } else if (entry.probe.mode === "open") {
    renderPlayerName();
  } else if (entry.probe.user) {
    renderSignedIn(entry.probe);
  } else if (entry.probe.mode === "discord") {
    renderDiscordSignIn();
  } else {
    renderAccountForm(entry.probe);
  }
  if (entry?.probe && !entry.probe.supported) {
    const warning = document.createElement("p");
    warning.className = "error";
    warning.textContent = "This server does not support your game version.";
    slot.append(warning);
  }
  updatePlay();
}

function renderFailure(address, failure) {
  const view = clone("offline-view");
  part(view, "field", "error").textContent = failure.identityChanged
    ? "This server no longer identifies itself as before. Only trust it again if its operator told you it was reinstalled."
    : failure.message;
  part(view, "action", "retry").addEventListener("click", () => probeServer(address));
  const trust = part(view, "action", "trust");
  trust.hidden = !failure.identityChanged;
  trust.addEventListener("click", async () => {
    overview = await invoke("trust_again", { address });
    await probeServer(address);
  });
  slot.append(view);
}

function renderPlayerName() {
  const view = clone("open-view");
  const form = part(view, "form", "player");
  form.elements.name.value = overview.playerName;
  form.addEventListener("submit", (event) => event.preventDefault());
  form.elements.name.addEventListener("change", async () => {
    try {
      overview = await invoke("set_player_name", { name: form.elements.name.value });
      say(ui.notice, "");
    } catch (failure) {
      say(ui.notice, failure.message, true);
    }
  });
  slot.append(view);
}

function renderSignedIn(probe) {
  const view = clone("signed-in-view");
  part(view, "field", "user").textContent = probe.user;
  part(view, "field", "initial").textContent = probe.user.slice(0, 1).toUpperCase();
  part(view, "field", "kind").textContent = probe.mode === "discord" ? "Discord account" : "BattleCat account";
  part(view, "action", "sign-out").addEventListener("click", async () => {
    try { await invoke("sign_out"); } catch (failure) { say(ui.notice, failure.message, true); return; }
    await probeServer(overview.selected);
  });
  const changes = probe.mode === "discord" ? probe.usernameChanges : null;
  if (changes && changes.max > 0) {
    part(view, "field", "changes").hidden = false;
    part(view, "field", "changes-left").textContent = changes.remaining === 0 ? "No changes left"
      : changes.remaining === 1 ? "1 change left" : `${changes.remaining} of ${changes.max} changes left`;
    const pips = part(view, "field", "pips");
    for (let index = 0; index < changes.max; index += 1) {
      const pip = document.createElement("span");
      pip.classList.toggle("used", index < changes.used);
      pips.append(pip);
    }
    const edit = part(view, "action", "edit-username");
    edit.disabled = changes.remaining === 0;
    edit.addEventListener("click", () => openUsernameDialog(probe));
  }
  slot.append(view);
}

const USERNAME = /^[A-Za-z0-9][A-Za-z0-9_.-]{2,23}$/;
let renaming = null;

function openUsernameDialog(probe) {
  renaming = probe;
  const { remaining } = probe.usernameChanges;
  const form = ui.usernameForm;
  form.reset();
  form.elements.username.value = probe.user;
  element("username-limit").textContent = remaining === 1 ? "You can change your username 1 more time."
    : `You can change your username ${remaining} more times.`;
  element("username-last").hidden = remaining !== 1;
  checkUsername();
  say(ui.usernameNotice, "");
  show(ui.usernameDialog);
  form.elements.username.select();
}

function checkUsername() {
  const value = ui.usernameForm.elements.username.value.trim();
  const hint = element("username-hint");
  const valid = USERNAME.test(value);
  const changed = value !== renaming?.user;
  hint.classList.toggle("error", value.length > 0 && !valid);
  hint.textContent = value.length > 0 && !valid ? "Use 3–24 letters, numbers, dots, hyphens or underscores, starting with a letter or number."
    : "3–24 letters, numbers, dots, hyphens or underscores.";
  element("username-save").disabled = !valid || !changed;
}

ui.usernameForm.elements.username.addEventListener("input", checkUsername);
part(ui.usernameForm, "action", "cancel").addEventListener("click", () => dismiss(ui.usernameDialog));
ui.usernameForm.addEventListener("submit", async (event) => {
  event.preventDefault();
  const username = ui.usernameForm.elements.username.value.trim();
  try {
    const updated = await busy(ui.usernameForm, () => invoke("change_username", { username }));
    probes.set(updated.address, { probe: updated });
    dismiss(ui.usernameDialog);
    say(ui.notice, `Your username is now ${updated.user}.`);
    renderList();
    renderView();
  } catch (failure) {
    say(ui.usernameNotice, failure.message, true);
    checkUsername();
  }
});

function renderDiscordSignIn() {
  const view = clone("discord-view");
  const button = part(view, "action", "discord-sign-in");
  button.addEventListener("click", async () => {
    button.disabled = true;
    button.textContent = "Waiting for Discord…";
    say(ui.notice, "Complete sign-in in your browser.");
    try {
      const signedIn = await invoke("sign_in_discord");
      probes.set(signedIn.address, { probe: signedIn });
      say(ui.notice, "");
      renderList();
      renderView();
    } catch (failure) {
      say(ui.notice, failure.message, true);
      button.disabled = false;
      button.textContent = "Sign in with Discord";
    }
  });
  slot.append(view);
}

function renderAccountForm(probe) {
  const view = clone("account-view");
  const form = part(view, "form", "account");
  const tabs = view.querySelector(".tabs");
  let registering = false;
  const select = (register) => {
    registering = register;
    tabs.querySelectorAll("[data-tab]").forEach((tab) => tab.setAttribute("aria-selected", String((tab.dataset.tab === "register") === register)));
    form.querySelectorAll('[data-only="register"]').forEach((item) => { item.hidden = !register; });
    form.elements.repeat.required = register;
    form.elements.password.autocomplete = register ? "new-password" : "current-password";
    part(form, "field", "submit").textContent = register ? "Create account" : "Sign in";
    say(ui.notice, "");
  };
  tabs.querySelectorAll("[data-tab]").forEach((tab) => tab.addEventListener("click", () => select(tab.dataset.tab === "register")));
  tabs.hidden = !probe.registration;
  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    const { username, password, repeat } = form.elements;
    if (registering && password.value !== repeat.value) {
      say(ui.notice, "The passwords do not match.", true);
      return;
    }
    try {
      const signedIn = await busy(form, () => invoke(registering ? "register" : "sign_in", { username: username.value, password: password.value }));
      probes.set(signedIn.address, { probe: signedIn });
      say(ui.notice, "");
      renderList();
      renderView();
    } catch (failure) {
      say(ui.notice, failure.message, true);
      password.value = "";
      repeat.value = "";
    }
  });
  slot.append(view);
}

function updatePlay() {
  const probe = probes.get(overview.selected)?.probe;
  const ready = probe !== undefined && probe.supported && (probe.mode === "open" || probe.user);
  const playing = running > 0 && !overview.multipleInstances;
  const updating = ["checking", "downloading", "installing", "restarting"].includes(update.state);
  if (queued) {
    ui.play.disabled = starting || updating;
    ui.play.dataset.state = "starting";
    ui.playLabel.textContent = queued.position ? `Cancel queue (#${queued.position})` : "Cancel queue";
  } else {
    ui.play.disabled = !ready || starting || playing || updating;
    ui.play.dataset.state = starting || updating ? "starting" : playing ? "playing" : "ready";
    ui.playLabel.textContent = update.state === "checking" ? "Checking…" : updating ? "Updating…" : starting ? "Starting…" : playing ? "Playing" : "Play";
  }
  const canSkipToP2p = Boolean(queued && queued.maxPlayers > 0 && probe?.hosting?.dedicated && probe?.hosting?.p2p);
  ui.playP2p.hidden = !canSkipToP2p;
  ui.playP2p.disabled = starting || updating;
  ui.social.disabled = !probe || (probe.mode !== "open" && !probe.user);
  if (ui.social.disabled || socialAddress !== overview.selected) ui.social.textContent = "Social";
  ui.running.hidden = !(running > 0 && overview.multipleInstances);
  ui.running.textContent = running === 1 ? "1 game running" : `${running} games running`;
}

let socialRevision = null;
let socialTimer;
let socialBusy = false;
let socialView = 0;
let socialRead = 0;
let refreshingSocial = false;
let socialAddress = null;
let checkingSocial = false;
const social = (action, value = "") => invoke("social", { action, value });

function socialRow(label, actions = []) {
  const row = document.createElement("li");
  const name = document.createElement("span");
  name.textContent = label;
  const controls = document.createElement("div");
  controls.className = "actions";
  for (const [text, action, id] of actions) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = text;
    button.addEventListener("click", () => changeSocial(action, id));
    controls.append(button);
  }
  row.append(name, controls);
  return row;
}

function socialSection(name, rows, empty) {
  const section = document.createElement("section");
  const heading = document.createElement("h3");
  heading.textContent = name;
  const list = document.createElement("ul");
  list.className = "social-list";
  list.append(...(rows.length ? rows : [socialRow(empty)]));
  section.append(heading, list);
  return section;
}

async function refreshSocial() {
  const view = socialView;
  const read = ++socialRead;
  const { profile, data } = await social("snapshot");
  if (!ui.socialDialog.open || view !== socialView || read !== socialRead || socialRevision === data.revision) return;
  socialRevision = data.revision;
  const { party, friends, requests, invites } = data;
  const leader = party?.ownerProfileId === profile;
  const members = new Set(party?.members.map(member => member.id));
  const friendRows = friends.map(friend => {
    const actions = [];
    if (leader && friend.sameBuild && party.members.length < 6 && !members.has(friend.id))
      actions.push(["Invite to party", "party/invite", friend.id]);
    actions.push(["Remove", "friends/remove", friend.id]);
    return socialRow(friend.username + (friend.online ? " · Online" : " · Offline"), actions);
  });
  const requestRows = requests.map(request => request.direction === "incoming"
    ? socialRow(request.username, [["Accept", "friends/accept", request.id], ["Decline", "friends/decline", request.id]])
    : socialRow(request.username + " · Sent", [["Cancel", "friends/cancel", request.id]]));
  const partyRows = (party?.members ?? []).map(member => {
    const actions = leader && member.id !== profile
      ? [["Make leader", "party/promote", member.id], ["Kick", "party/kick", member.id]] : [];
    return socialRow(member.username + (member.id === party.ownerProfileId ? " · Leader" : ""), actions);
  });
  if (partyRows.length > 1) partyRows.push(socialRow("", [["Leave party", "party/leave"]]));
  if (!party && data.playing) partyRows.push(socialRow("No party", [["Create party", "party/create"]]));
  const inviteRows = invites.map(invite => invite.direction === "incoming"
    ? socialRow(invite.username, [["Join", "party/accept", invite.id], ["Decline", "party/decline", invite.id]])
    : socialRow(invite.username + " · Sent", [["Cancel", "party/cancel", invite.id]]));
  ui.socialState.replaceChildren(socialSection("Friends", friendRows, "No friends yet."),
    socialSection("Friend requests", requestRows, "No pending requests."),
    socialSection("Party", partyRows, "Enter the game to create a party."),
    socialSection("Party invites", inviteRows, "No pending invites."));
  if (partyRows.length > 1) {
    const hint = document.createElement("p");
    hint.className = "muted";
    hint.textContent = "Have the leader select a playlist in Play, then have every member select the same playlist.";
    ui.socialState.append(hint);
  }
}

async function runSocial(action) {
  if (socialBusy) return;
  socialBusy = true;
  const view = socialView;
  try { await action(view); }
  catch (error) {
    if (view === socialView) say(ui.socialNotice, error.message, true);
  } finally { socialBusy = false; }
}

function changeSocial(action, id) {
  return runSocial(async view => {
    socialRead++;
    await social(action, id);
    if (view !== socialView) return;
    say(ui.socialNotice, "Saved.");
    await refreshSocial();
  });
}

async function pollSocial(showError) {
  if (refreshingSocial || socialBusy) return;
  refreshingSocial = true;
  const view = socialView;
  try { await refreshSocial(); }
  catch (error) {
    if (showError && view === socialView) say(ui.socialNotice, error.message, true);
  } finally { refreshingSocial = false; }
}

ui.social.addEventListener("click", () => {
  socialRevision = null;
  socialView++;
  ui.socialSearch.reset();
  ui.socialResults.replaceChildren();
  ui.socialResults.hidden = true;
  ui.socialState.replaceChildren();
  say(ui.socialNotice, "");
  show(ui.socialDialog);
  void pollSocial(true);
  socialTimer = setInterval(() => void pollSocial(false), 3000);
});
ui.socialDialog.addEventListener("close", () => {
  socialView++;
  clearInterval(socialTimer);
});
ui.socialSearch.addEventListener("submit", event => {
  event.preventDefault();
  const query = ui.socialSearch.elements.query.value.trim();
  if (!query) return;
  void runSocial(async view => {
    const { data } = await social("search", query);
    if (view !== socialView) return;
    ui.socialResults.hidden = false;
    ui.socialResults.replaceChildren(...(data.players.length ? data.players.map(player =>
      socialRow(player.username, [["Send request", "friends/send", player.id]])) : [socialRow("No matching players.")]));
    say(ui.socialNotice, "");
  });
});

setInterval(async () => {
  if (checkingSocial || ui.social.disabled || ui.socialDialog.open) return;
  const address = overview.selected;
  checkingSocial = true;
  try {
    const reply = await social("notifications");
    if (overview.selected !== address || ui.socialDialog.open) return;
    const pending = reply ? [...reply.data.requests, ...reply.data.invites]
      .filter(item => item.direction === "incoming").length : 0;
    socialAddress = address;
    ui.social.textContent = pending ? `Social (${pending})` : "Social";
  } catch {
    if (overview.selected === address) ui.social.textContent = "Social";
  } finally { checkingSocial = false; }
}, 15000);

async function probeServer(address) {
  probes.set(address, { checking: true });
  renderList();
  if (address === overview.selected) renderView();
  try {
    probes.set(address, { probe: await invoke("probe", { address }) });
  } catch (failure) {
    probes.set(address, { failure });
  }
  if (!overview.servers.some((server) => server.address === address)) return;
  renderList();
  if (address === overview.selected) renderView();
}

async function select(address) {
  if (address === overview.selected) return;
  overview = await invoke("select_server", { address });
  say(ui.notice, "");
  renderList();
  renderView();
  if (!probes.get(address)?.probe) await probeServer(address);
}

ui.featuredApply.addEventListener("click", () => {
  const official = overview?.servers?.find((s) => s.official);
  const officialProbe = official ? probes.get(official.address)?.probe : null;
  const discordUrl = official?.discordUrl || officialProbe?.discordUrl || null;
  ui.featuredInfoDiscord.hidden = !discordUrl;
  ui.featuredInfoDiscord.dataset.url = discordUrl ?? "";
  show(ui.featuredInfoDialog);
});

ui.featuredInfoClose.addEventListener("click", () => dismiss(ui.featuredInfoDialog));

ui.featuredInfoDiscord.addEventListener("click", async () => {
  const url = ui.featuredInfoDiscord.dataset.url;
  if (!url) return;
  try { await invoke("open_external_url", { url }); }
  catch (failure) { say(ui.notice, failure.message, true); }
});

element("add").addEventListener("click", () => {
  ui.check.reset();
  ui.confirm.reset();
  ui.confirm.hidden = true;
  checked = null;
  say(ui.addNotice, "");
  show(ui.addDialog);
});

ui.check.elements.address.addEventListener("input", () => {
  ui.confirm.hidden = true;
  checked = null;
});

ui.check.addEventListener("submit", async (event) => {
  event.preventDefault();
  say(ui.addNotice, "Checking…");
  try {
    checked = await busy(ui.check, () => invoke("check_address", { address: ui.check.elements.address.value }));
  } catch (failure) {
    say(ui.addNotice, failure.message, true);
    return;
  }
  const details = [MODES[checked.mode]];
  if (checked.mode === "accounts") details.push(checked.registration ? "registration open" : "registration closed");
  if (!checked.supported) details.push("does not support your game version");
  part(ui.confirm, "field", "state").dataset.state = checked.supported ? "online" : "version";
  part(ui.confirm, "field", "name").textContent = checked.name;
  part(ui.confirm, "field", "summary").textContent = details.join(" · ");
  ui.confirm.elements.name.value = checked.name.slice(0, 40);
  ui.confirm.hidden = false;
  say(ui.addNotice, "");
});

ui.confirm.addEventListener("submit", async (event) => {
  event.preventDefault();
  try {
    overview = await invoke("add_server", { name: ui.confirm.elements.name.value, address: checked.address });
  } catch (failure) {
    say(ui.addNotice, failure.message, true);
    return;
  }
  probes.set(checked.address, { probe: checked });
  dismiss(ui.addDialog);
  say(ui.notice, "");
  renderList();
  renderView();
});

element("settings").addEventListener("click", () => {
  ui.multiple.checked = overview.multipleInstances;
  ui.hosting.checked = overview.allowHosting;
  ui.inputFix.checked = overview.inputFix;
  element("version").textContent = overview.version;
  say(ui.settingsNotice, "");
  show(ui.settingsDialog);
});

ui.multiple.addEventListener("change", async () => {
  try {
    overview = await invoke("set_multiple_instances", { enabled: ui.multiple.checked });
  } catch (failure) {
    ui.multiple.checked = overview.multipleInstances;
    say(ui.settingsNotice, failure.message, true);
  }
  updatePlay();
});

ui.hosting.addEventListener("change", async () => {
  try {
    overview = await invoke("set_allow_hosting", { enabled: ui.hosting.checked });
  } catch (failure) {
    ui.hosting.checked = overview.allowHosting;
    say(ui.settingsNotice, failure.message, true);
  }
});

ui.inputFix.addEventListener("change", async () => {
  try {
    overview = await invoke("set_input_fix", { enabled: ui.inputFix.checked });
  } catch (failure) {
    ui.inputFix.checked = overview.inputFix;
    say(ui.settingsNotice, failure.message, true);
  }
});

function showMapData({ state, maps, total, megabytesLeft }) {
  const have = `${maps} of ${total} maps`;
  ui.mapData.textContent = {
    off: "",
    checking: "Checking map data…",
    downloading: `Downloading map data: ${have} ready, ${megabytesLeft} MB left.`,
    paused: `${have} ready. The download continues after your game.`,
    ready: `All ${total} maps are ready.`,
    failed: total ? `${have} ready. The rest could not be downloaded; it is tried again at the next start.`
      : "Map data could not be downloaded. It is tried again at the next start.",
  }[state];
}

function openServerSettings() {
  const server = selected();
  const probe = probes.get(server.address)?.probe;
  ui.rename.hidden = Boolean(server.featured);
  ui.rename.elements.name.value = server.name;
  ui.changePassword.reset();
  ui.changePassword.hidden = !(probe?.mode === "accounts" && probe.user);
  ui.remove.textContent = "Remove server";
  ui.remove.disabled = Boolean(server.featured);
  say(ui.serverNotice, "");
  show(ui.serverDialog);
}

ui.rename.addEventListener("submit", async (event) => {
  event.preventDefault();
  try {
    overview = await invoke("rename_server", { address: overview.selected, name: ui.rename.elements.name.value });
  } catch (failure) {
    say(ui.serverNotice, failure.message, true);
    return;
  }
  dismiss(ui.serverDialog);
  renderList();
  renderView();
});

ui.remove.addEventListener("click", async () => {
  if (ui.remove.textContent !== "Click again to remove") {
    ui.remove.textContent = "Click again to remove";
    return;
  }
  const address = overview.selected;
  try {
    overview = await invoke("remove_server", { address });
  } catch (failure) {
    say(ui.serverNotice, failure.message, true);
    return;
  }
  probes.delete(address);
  dismiss(ui.serverDialog);
  renderList();
  renderView();
  if (!probes.get(overview.selected)?.probe) await probeServer(overview.selected);
});

ui.changePassword.addEventListener("submit", async (event) => {
  event.preventDefault();
  const { current, new: next } = ui.changePassword.elements;
  try {
    await busy(ui.changePassword, () => invoke("change_password", { current: current.value, new: next.value }));
    ui.changePassword.reset();
    say(ui.serverNotice, "Your password was changed.");
  } catch (failure) {
    say(ui.serverNotice, failure.message, true);
  }
});

let queued = null;
let queueTimer = null;

async function leaveQueue(silent = false) {
  clearTimeout(queueTimer);
  queueTimer = null;
  if (!queued) return;
  queued = null;
  updatePlay();
  if (!silent) say(ui.notice, "");
  try { await invoke("queue_leave"); } catch {}
}

function showQueueStatus(status) {
  queued = status;
  updatePlay();
  if (status.maxPlayers === 0) {
    say(ui.notice, `Server is in maintenance mode — Position #${status.position} in queue. The game will start automatically when maintenance ends.`);
  } else {
    say(ui.notice, `Server full (${status.active} / ${status.maxPlayers}) — Position #${status.position} in queue (of ${status.queueLength}). The game will start automatically when a spot opens.`);
  }
}

async function pollQueue() {
  if (!queued) return;
  try {
    const status = await invoke("queue_status");
    if (!queued) return;
    if (status.status === "ready") {
      queued = null;
      clearTimeout(queueTimer);
      queueTimer = null;
      starting = true;
      updatePlay();
      say(ui.notice, "Spot reserved! Starting the game…");
      try {
        await invoke("play");
        say(ui.notice, "");
      } catch (failure) {
        say(ui.notice, failure.message, true);
      }
      starting = false;
      updatePlay();
      return;
    }
    if (status.status === "queued") {
      showQueueStatus(status);
      queueTimer = setTimeout(pollQueue, status.pollMs || 3000);
      return;
    }
    await leaveQueue(true);
    say(ui.notice, "You left the queue. Press Play to rejoin.");
  } catch (failure) {
    if (queued) queueTimer = setTimeout(pollQueue, 3000);
  }
}

ui.play.addEventListener("click", async () => {
  if (queued) {
    await leaveQueue();
    return;
  }
  starting = true;
  updatePlay();
  say(ui.notice, "");
  try {
    await invoke("play");
  } catch (failure) {
    if (failure.serverFull) {
      try {
        const status = await invoke("queue_join");
        if (status.status === "ready") {
          await invoke("play");
        } else if (status.status === "queued") {
          showQueueStatus(status);
          queueTimer = setTimeout(pollQueue, status.pollMs || 3000);
        } else {
          say(ui.notice, failure.message, true);
        }
      } catch (qErr) {
        say(ui.notice, qErr.message, true);
      }
    } else {
      say(ui.notice, failure.message, true);
    }
  }
  starting = false;
  updatePlay();
});

ui.playP2p.addEventListener("click", async () => {
  const server = selected();
  starting = true;
  updatePlay();
  await leaveQueue(true);
  try {
    overview = await invoke("set_server_p2p", { address: server.address, enabled: true });
    renderView();
    say(ui.notice, "Switching to peer-to-peer mode…");
    await invoke("play");
    say(ui.notice, "");
  } catch (failure) {
    say(ui.notice, failure.message, true);
  }
  starting = false;
  updatePlay();
});

const MB = (bytes) => (bytes / 1048576).toFixed(1);

const strip = {
  root: element("update"),
  title: element("update-title"),
  message: element("update-message"),
  progress: element("update-progress"),
  log: element("update-log"),
  retry: element("update-retry"),
  close: element("update-close"),
};
let stripTimer;

function showStrip(kind, title, message = "", { progress = null, actions = false, close = false } = {}) {
  clearTimeout(stripTimer);
  const appearing = strip.root.hidden;
  strip.root.hidden = false;
  strip.root.dataset.kind = kind;
  strip.root.title = "";
  strip.title.textContent = title;
  strip.message.textContent = message;
  strip.progress.hidden = progress === null;
  strip.progress.classList.toggle("indeterminate", progress === true);
  if (typeof progress === "number") strip.progress.firstElementChild.style.width = `${Math.round(progress * 100)}%`;
  strip.log.hidden = !actions;
  strip.retry.hidden = !actions;
  strip.close.hidden = !close;
  if (appearing && !calm.matches) {
    strip.root.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 220, easing: "ease-out" });
  }
}

function hideStrip() {
  clearTimeout(stripTimer);
  strip.root.hidden = true;
}

function showUpdate(status) {
  update = status;
  const version = element("client-version");
  if (version) version.textContent = status.version ? `client ${status.version}` : "";
  const release = element("client-release");
  if (release) release.textContent = clientRelease();
  switch (status.state) {
    case "checking": hideStrip(); break;
    case "downloading":
      showStrip("busy", `Downloading update ${status.version}`, `${MB(status.received)} of ${MB(status.total)} MB`,
        { progress: status.total ? status.received / status.total : true });
      break;
    case "installing": showStrip("busy", `Installing update ${status.version}`, "Replacing the client files…", { progress: true }); break;
    case "restarting": showStrip("busy", `Update ${status.version} installed`, "Restarting the launcher…", { progress: true }); break;
    case "failed":
      showStrip("error", "Update failed", status.version ? `${status.message} You can still play with release ${status.version}.` : status.message,
        { actions: true, close: true });
      strip.root.title = status.detail || "";
      break;
    case "ready":
      if (status.updated) {
        showStrip("done", `Updated to release ${status.version}`, "You have the newest BattleCat files.", { close: true });
        stripTimer = setTimeout(hideStrip, 5000);
      } else {
        hideStrip();
      }
      break;
  }
  if (overview) updatePlay();
}

strip.close.addEventListener("click", hideStrip);
strip.retry.addEventListener("click", () => invoke("retry_update"));
strip.log.addEventListener("click", async () => {
  try { await invoke("open_logs"); } catch (failure) { say(ui.notice, failure.message, true); }
});

listen("update", ({ payload }) => showUpdate(payload));

listen("games", ({ payload }) => {
  running = payload;
  updatePlay();
});

listen("maps", ({ payload }) => showMapData(payload));

listen("featured", ({ payload }) => {
  const previous = new Set(overview?.servers?.map(({ address }) => address) ?? []);
  overview = payload;
  renderList();
  renderView();
  for (const { address } of overview.servers) {
    if (!previous.has(address)) void probeServer(address);
  }
});

setInterval(async () => {
  if (!overview || starting || queued || running > 0 || document.hidden) return;
  const address = overview.selected;
  const current = probes.get(address);
  if (!current?.probe) return;
  try {
    const fresh = await invoke("probe", { address });
    if (overview.selected !== address) return;
    probes.set(address, { probe: fresh });
    const playersText = formatPlayers(fresh.capacity);
    const cell = element("player-count");
    if (cell && playersText) cell.textContent = playersText;
    const pingText = formatPing(fresh.pingMs);
    const pingCell = element("server-ping");
    if (pingCell && pingText) {
      pingCell.textContent = pingText;
      pingCell.dataset.quality = pingQuality(fresh.pingMs);
    }
    const server = selected();
    const regionCell = element("server-region");
    const region = regionText(server, regionsOf(server, fresh));
    if (regionCell && region) regionCell.textContent = region;
    const regionPanel = ui.view.querySelector('[data-field="region-panel"]');
    // Refilling an open menu would close it.
    if (regionPanel && !regionPanel.contains(document.activeElement)) fillRegionMenu(regionPanel, server, fresh);
    const statusText = ui.view.querySelector('[data-field="status-text"]');
    if (statusText && fresh.supported) statusText.textContent = playersText ? `Online · ${playersText}` : "Online";
    renderList();
  } catch {}
}, 30000);

document.addEventListener("contextmenu", (event) => event.preventDefault());

(async () => {
  overview = await invoke("overview");
  showUpdate(await invoke("update_status"));
  showMapData(await invoke("map_data"));
  renderList();
  renderView();
  await Promise.all(overview.servers.map(({ address }) => probeServer(address)));
})();
