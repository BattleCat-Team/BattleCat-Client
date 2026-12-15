"use strict";

const { invoke } = window.__TAURI__.core;
const { listen } = window.__TAURI__.event;

const element = (id) => document.getElementById(id);
const ui = {
  servers: element("servers"),
  view: element("view"),
  notice: element("notice"),
  play: element("play"),
  playLabel: element("play-label"),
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
  settingsNotice: element("settings-notice"),
};

const MODES = { open: "Free profiles", accounts: "Account required", discord: "Discord required" };

let overview = null;
const probes = new Map();
let starting = false;
let running = 0;
let checked = null;

function say(target, text, error = false) {
  target.textContent = text ?? "";
  target.classList.toggle("error", error);
}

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

function renderList() {
  ui.servers.replaceChildren(...overview.servers.map(({ name, address }) => {
    const [state, meta] = describe(probes.get(address));
    const item = document.createElement("li");
    item.setAttribute("role", "option");
    item.setAttribute("aria-selected", String(address === overview.selected));
    const dot = document.createElement("span");
    dot.className = "dot";
    dot.dataset.state = state;
    const title = document.createElement("span");
    title.className = "name";
    title.textContent = name;
    const detail = document.createElement("span");
    detail.className = "meta";
    detail.append(dot, meta);
    item.append(title, detail);
    item.addEventListener("click", () => select(address));
    return item;
  }));
}

function renderView() {
  const server = selected();
  const entry = probes.get(server.address);
  const head = clone("server-head");
  part(head, "field", "name").textContent = server.name;
  part(head, "field", "address").textContent = server.address.replace(/^https:\/\//, "");
  part(head, "action", "settings").addEventListener("click", openServerSettings);
  ui.view.replaceChildren(head);
  if (!entry || entry.checking) {
    ui.view.append(clone("checking-view"));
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
    ui.view.append(warning);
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
  ui.view.append(view);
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
  ui.view.append(view);
}

function renderSignedIn(probe) {
  const view = clone("signed-in-view");
  part(view, "field", "user").textContent = probe.user;
  part(view, "action", "sign-out").addEventListener("click", async () => {
    try { await invoke("sign_out"); } catch (failure) { say(ui.notice, failure.message, true); return; }
    await probeServer(overview.selected);
  });
  const changes = probe.mode === "discord" ? probe.usernameChanges : null;
  if (changes && changes.remaining > 0) {
    const editButton = part(view, "action", "edit-username");
    const form = part(view, "form", "username");
    const cancelButton = part(view, "action", "cancel-username");
    editButton.hidden = false;
    editButton.addEventListener("click", () => {
      form.elements.username.value = probe.user;
      form.hidden = false;
      editButton.hidden = true;
      say(ui.notice, "");
      form.elements.username.focus();
      form.elements.username.select();
    });
    cancelButton.addEventListener("click", () => {
      form.hidden = true;
      editButton.hidden = false;
      say(ui.notice, "");
    });
    form.addEventListener("submit", async (event) => {
      event.preventDefault();
      const nextName = form.elements.username.value.trim();
      try {
        const updated = await busy(form, () => invoke("change_username", { username: nextName }));
        probes.set(updated.address, { probe: updated });
        say(ui.notice, "Your username was changed.");
        renderList();
        renderView();
      } catch (failure) {
        say(ui.notice, failure.message, true);
      }
    });
  }
  ui.view.append(view);
}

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
  ui.view.append(view);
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
  ui.view.append(view);
}

function updatePlay() {
  const probe = probes.get(overview.selected)?.probe;
  const ready = probe !== undefined && probe.supported && (probe.mode === "open" || probe.user);
  const playing = running > 0 && !overview.multipleInstances;
  ui.play.disabled = !ready || starting || playing;
  ui.social.disabled = !probe || (probe.mode !== "open" && !probe.user);
  if (ui.social.disabled || socialAddress !== overview.selected) ui.social.textContent = "Social";
  ui.play.dataset.state = starting ? "starting" : playing ? "playing" : "ready";
  ui.playLabel.textContent = starting ? "Starting…" : playing ? "Playing" : "Play";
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
  ui.socialDialog.showModal();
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

element("add").addEventListener("click", () => {
  ui.check.reset();
  ui.confirm.reset();
  ui.confirm.hidden = true;
  checked = null;
  say(ui.addNotice, "");
  ui.addDialog.showModal();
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
  ui.addDialog.close();
  say(ui.notice, "");
  renderList();
  renderView();
});

element("settings").addEventListener("click", () => {
  ui.multiple.checked = overview.multipleInstances;
  element("version").textContent = overview.version;
  say(ui.settingsNotice, "");
  ui.settingsDialog.showModal();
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

function openServerSettings() {
  const server = selected();
  const probe = probes.get(server.address)?.probe;
  ui.rename.elements.name.value = server.name;
  ui.changePassword.reset();
  ui.changePassword.hidden = !(probe?.mode === "accounts" && probe.user);
  ui.remove.textContent = "Remove server";
  ui.remove.disabled = overview.servers.length < 2;
  say(ui.serverNotice, "");
  ui.serverDialog.showModal();
}

ui.rename.addEventListener("submit", async (event) => {
  event.preventDefault();
  try {
    overview = await invoke("rename_server", { address: overview.selected, name: ui.rename.elements.name.value });
  } catch (failure) {
    say(ui.serverNotice, failure.message, true);
    return;
  }
  ui.serverDialog.close();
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
  ui.serverDialog.close();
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

ui.play.addEventListener("click", async () => {
  starting = true;
  updatePlay();
  say(ui.notice, "");
  try {
    await invoke("play");
  } catch (failure) {
    say(ui.notice, failure.message, true);
  }
  starting = false;
  updatePlay();
});

listen("games", ({ payload }) => {
  running = payload;
  updatePlay();
});

document.addEventListener("contextmenu", (event) => event.preventDefault());

(async () => {
  overview = await invoke("overview");
  renderList();
  renderView();
  await Promise.all(overview.servers.map(({ address }) => probeServer(address)));
})();
