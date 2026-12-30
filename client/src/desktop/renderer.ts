type Account = { user_id: number; username: string };
type SearchAccount = Account & { display_name: string };
type GroupMember = SearchAccount & { owner: boolean };
type Friend = Account & { online: boolean };
type FriendRequest = { requester_id: number; username: string };
type Group = { group_id: number; name: string; owner_id: number };
type ChatMessage = { message_id: number; sender_id: number; body: string; created_at: number };
type GroupInvite = { group_id: number; group_name: string; inviter_username: string };
type ServerEvent =
  | { action: "presence"; data: { user_id: number; online: boolean } }
  | { action: "group_invite" }
  | { action: "group_changed"; data: { group_id: number; change: "joined" | "removed" | "left"; user_id: number } }
  | { action: "friend_request" | "friend_accepted" | "friend_declined" | "friend_removed"; data: { user_id: number } }
  | { action: "chat_started" | "chat_ended"; data: { peer_id: number; reason: string } }
  | { action: "private_message"; data: ChatMessage & { recipient_id: number } }
  | { action: "message_delivered"; data: { message_id: number; recipient_id: number; status: "delivered" } }
  | { action: "group_message"; data: ChatMessage & { group_id: number } };

declare const chat: {
  connect(): Promise<void>;
  request<T>(action: string, data?: object): Promise<T>;
  onEvent(receive: (message: ServerEvent) => void): void;
  onClose(receive: () => void): void;
  onStyleChange(receive: () => void): void;
};

chat.onStyleChange(() => {
  const link = document.querySelector<HTMLLinkElement>('link[rel="stylesheet"]');
  if (link) link.href = "style.css?v=" + Date.now();
});

function element<T extends HTMLElement = HTMLElement>(id: string) {
  return document.getElementById(id) as T;
}

/** Tự đổi ảnh chỉ khi ảnh thứ hai đã tải thành công. */
function startLoginSlideshow() {
  const stack = element("login-photos");
  const photo = new Image();
  photo.alt = "Nhóm bạn ngồi trò chuyện ở điểm dừng chân";
  photo.className = "station-photo second-photo";
  photo.onload = () => {
    stack.append(photo);
    stack.classList.add("is-stacked");
    const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)");
    window.setInterval(() => {
      if (!reduceMotion.matches && !document.hidden && !element("entry").hidden)
        stack.classList.toggle("show-second");
    }, 5200);
  };
  photo.src = "rest-stop.jpg";
}

startLoginSlideshow();

function request<T>(action: string, data: object = {}) {
  return chat.request<T>(action, data);
}

const notice = element("notice");
let noticeTimer: number | undefined;

/** Thông báo chung tự ẩn sau 3 giây. Lỗi trong biểu mẫu vẫn hiện cạnh ô nhập. */
function feedback(target: HTMLElement, text = "") {
  target.textContent = text;
  if (target === notice) {
    window.clearTimeout(noticeTimer);
    notice.hidePopover();
    if (text) {
      notice.showPopover();
      noticeTimer = window.setTimeout(() => notice.hidePopover(), 3000);
    }
    return;
  }
  target.hidden = !text;
}

function errorText(error: unknown) {
  return String(error instanceof Error ? error.message : error)
    .replace(/^Error invoking remote method '[^']+': Error: /, "");
}

async function run(button: HTMLButtonElement, errorBox: HTMLElement, work: () => Promise<void>) {
  if (button.disabled) return;
  button.disabled = true;
  button.setAttribute("aria-busy", "true");
  feedback(errorBox);
  try { await work(); }
  catch (error) { feedback(errorBox, errorText(error)); }
  finally {
    button.disabled = false;
    button.removeAttribute("aria-busy");
  }
}

const authForm = element<HTMLFormElement>("auth");
const groupSearch = element<HTMLInputElement>("group-search");
const friendSearch = element<HTMLInputElement>("friend-search");
const friendDialog = element<HTMLDialogElement>("friend-dialog");
const friendNameInput = element<HTMLInputElement>("friend-display-name");
const friendFeedback = element("friend-feedback");
const friendResults = element("friend-results");
const bodyInput = element<HTMLTextAreaElement>("body");
const privateBody = element<HTMLTextAreaElement>("private-body");
const privateThread = element("private-thread");
const privateOlder = element<HTMLButtonElement>("private-older");
const thread = element("thread");
let account: Account | undefined;
let active: Group | undefined;
let groups: Group[] = [];
let friends: Friend[] = [];
let onlineOnly = false;
let inviteTargetGroup: Group | undefined;
let choosingCreateInvitees = false;
const createInvitees = new Map<number, SearchAccount>();
let accountSearchVersion = 0;
const profileDialog = element<HTMLDialogElement>("profile-dialog");
const friendRequestsDialog = element<HTMLDialogElement>("friend-requests-dialog");
const removeFriendDialog = element<HTMLDialogElement>("remove-friend-dialog");
let friendRequestsVersion = 0;
let removingFriend: Friend | undefined;
let registering = false;
let beforeId: number | null = null;
let privatePeer: number | undefined;
let viewedPeer: number | undefined; // Có thể xem tin đã nhận khi người gửi offline.
let incomingChat = false;
let privateBefore: number | null = null;
let privateViewVersion = 0;
let historyVersion = 0;
const savedMessages = new Map<number, Map<number, ChatMessage>>();
const removedGroups = new Set<number>();
const privateMessages = new Map<number, Map<number, ChatMessage>>();
const storedPrivate = new Set<number>();
const deliveredPrivate = new Set<number>();
const unreadPeers = new Map<number, number>();
const unreadGroups = new Map<number, number>();
let loginEvents: ServerEvent[] | undefined;
const presence = new Map<number, boolean>();
const incomingInvites = new Map<number, GroupInvite>();
let inviteVersion = 0;

function endSession() {
  feedback(notice);
  account = undefined;
  active = undefined;
  privatePeer = undefined;
  incomingChat = false;
  showPrivateChat();
  historyVersion++;
  groups = [];
  friends = [];
  friendRequestsVersion++;
  removingFriend = undefined;
  profileDialog.close();
  element<HTMLDialogElement>("members-dialog").close();
  element<HTMLFormElement>("password-form").reset();
  friendRequestsDialog.close();
  removeFriendDialog.close();
  element("friend-requests").replaceChildren();
  element("open-friend-requests").textContent = "Lời mời kết bạn";
  savedMessages.clear();
  removedGroups.clear();
  privateMessages.clear();
  storedPrivate.clear();
  deliveredPrivate.clear();
  unreadPeers.clear();
  unreadGroups.clear();
  loginEvents = undefined;
  element("private-messages").replaceChildren();
  presence.clear();
  incomingInvites.clear();
  inviteVersion++;
  renderInvites();
  bodyInput.value = "";
  groupSearch.value = "";
  friendSearch.value = "";
  setFriendFilter(false);
  friendDialog.close();
  element<HTMLDialogElement>("action-dialog").close();
  element<HTMLDialogElement>("invite-inbox").close();
  element("workspace").hidden = true;
  element("app-topbar").hidden = true;
  element("logout").hidden = true;
  element("entry").hidden = false;
}

const loginPassword = element<HTMLInputElement>("login-password");
const togglePassword = element<HTMLButtonElement>("toggle-password");
let authAnimation: Animation | undefined;

function setPasswordVisible(visible: boolean) {
  loginPassword.type = visible ? "text" : "password";
  togglePassword.dataset.visible = String(visible);
  togglePassword.setAttribute("aria-label", visible ? "Ẩn mật khẩu" : "Hiện mật khẩu");
}

togglePassword.onclick = () => setPasswordVisible(loginPassword.type === "password");

element("auth-switch").onclick = () => {
  if (element<HTMLButtonElement>("auth-submit").disabled) return;
  registering = !registering;
  const title = registering ? "Đăng ký" : "Đăng nhập";
  element("auth-title").textContent = title;
  element("auth-submit").textContent = title;
  element("auth-switch-copy").textContent = registering ? "Đã có tài khoản?" : "Chưa có tài khoản?";
  element("auth-switch").textContent = registering ? "Đăng nhập" : "Đăng ký";
  loginPassword.autocomplete = registering ? "new-password" : "current-password";
  setPasswordVisible(false);
  feedback(element("auth-error"));
  if (!matchMedia("(prefers-reduced-motion: reduce)").matches) {
    authAnimation?.cancel();
    authAnimation = element("auth-fields").animate(
      [{ opacity: .65, transform: "translateY(3px)" }, { opacity: 1, transform: "none" }],
      { duration: 190, easing: "ease-out" },
    );
  }
};

authForm.onsubmit = (event) => {
  event.preventDefault();
  void run(element("auth-submit"), element("auth-error"), async () => {
    const form = new FormData(authForm);
    try { await chat.connect(); }
    catch { throw new Error("Chưa thể mở CHAT_APP. Vui lòng thử lại."); }
    const credentials = { username: String(form.get("username")), password: String(form.get("password")) };
    if (registering) await request("register", credentials);
    // IPC có thể chuyển event trước khi Promise đăng nhập được giải quyết.
    const waiting: ServerEvent[] = [];
    loginEvents = waiting;
    try {
      const user = await request<Account>("login", credentials);
      if (loginEvents !== waiting) return;
      account = user;
    } finally {
      if (loginEvents === waiting) loginEvents = undefined;
    }
    loginPassword.value = "";
    setPasswordVisible(false);
    showAccountName(account.username);
    element("entry").hidden = true;
    element("workspace").hidden = false;
    element("app-topbar").hidden = false;
    element("logout").hidden = false;
    feedback(notice);
    selectGroup(undefined);
    for (const event of waiting) handleEvent(event);
    renderFriends();
    void refreshInvites();
    void refreshFriendRequests();
    const signedIn = account;
    void request<{ display_name: string }>("get_profile").then((profile) => {
      if (account === signedIn) showAccountName(profile.display_name);
    }).catch(() => { /* Tên đăng nhập vẫn dùng được khi chưa tải hồ sơ. */ });
    try { await refreshLists(); } catch (error) { feedback(notice, errorText(error)); }
  });
};

element<HTMLButtonElement>("logout").onclick = (event) => {
  void run(event.currentTarget as HTMLButtonElement, notice, async () => {
    await request("logout");
    endSession();
    feedback(notice, "Đã đăng xuất.");
  });
};

function initials(name: string) {
  return (Array.from(name.trim().normalize())[0] ?? "").toLocaleUpperCase("vi");
}

function avatar(name: string) {
  const badge = document.createElement("span");
  badge.className = "avatar";
  badge.textContent = initials(name);
  badge.setAttribute("aria-hidden", "true");
  return badge;
}

function searchText(value: string) {
  return value.trim().toLocaleLowerCase("vi").normalize("NFD")
    .replace(/\p{M}/gu, "").replace(/đ/g, "d");
}

function emptyList(container: HTMLElement, message: string) {
  const text = document.createElement("p");
  text.className = "list-empty";
  text.textContent = message;
  container.append(text);
}

/** Hiện số tin chưa đọc trong phiên, giữ số chính xác trong nhãn trợ năng. */
function appendUnreadBadge(parent: HTMLElement, count: number | undefined) {
  if (!count) return;
  const badge = document.createElement("span");
  badge.className = "unread-count chat-pending";
  badge.textContent = count > 99 ? "99+" : String(count);
  badge.setAttribute("aria-label", count + " tin chưa đọc");
  badge.title = count + " tin chưa đọc";
  parent.append(badge);
}

function renderGroups() {
  const container = element("groups");
  container.replaceChildren();
  const term = searchText(groupSearch.value);
  const results = groups.filter((group) => searchText(group.name).includes(term));
  if (!results.length)
    emptyList(container, term ? "Không tìm thấy nhóm phù hợp." : "Bạn chưa tham gia nhóm nào.");
  for (const group of results) {
    const button = document.createElement("button");
    button.className = "group";
    const name = document.createElement("span");
    name.className = "group-name";
    name.textContent = group.name;
    button.append(avatar(group.name), name);
    appendUnreadBadge(button, unreadGroups.get(group.group_id));
    button.setAttribute("aria-current", String(element("private-conversation").hidden
      && active?.group_id === group.group_id));
    button.onclick = () => selectGroup(group);
    container.append(button);
  }
}

function renderFriends() {
  const container = element("friends");
  container.replaceChildren();
  const online = (friend: Friend) => presence.get(friend.user_id) ?? friend.online;
  updateChatButtons();
  element("private-chat").hidden = !privatePeer;
  element("private-peer").textContent = privatePeer
    ? incomingChat ? peerName(privatePeer) + " muốn trò chuyện" : "Đang trò chuyện với " + peerName(privatePeer)
    : "";
  const currentFriend = friends.find((friend) => friend.user_id === viewedPeer);
  if (currentFriend) element("private-title").textContent = currentFriend.username;
  element("remove-friend").hidden = !currentFriend;
  element("private-composer").hidden = !currentFriend;
  element("start-private-session").hidden = !currentFriend || !online(currentFriend) || !!privatePeer;
  element("all-friends").textContent = "Tất cả " + friends.length;
  element("online-friends").textContent = "Trực tuyến " + friends.filter(online).length;
  const term = searchText(friendSearch.value);
  const results = friends.filter((friend) =>
    (!onlineOnly || online(friend)) && searchText(friend.username).includes(term));
  results.sort((a, b) => Number(incomingChat && b.user_id === privatePeer)
    - Number(incomingChat && a.user_id === privatePeer)
    || Number(online(b)) - Number(online(a)) || a.username.localeCompare(b.username, "vi"));
  if (!results.length) emptyList(container, term ? "Không tìm thấy bạn bè phù hợp."
    : onlineOnly ? "Chưa có bạn bè trực tuyến." : "Chưa có bạn bè.");
  for (const friend of results) {
    const row = document.createElement("div");
    row.className = "contact";
    const text = document.createElement("div");
    const name = document.createElement("strong");
    name.textContent = friend.username;
    const detail = document.createElement("small");
    detail.textContent = online(friend) ? "Trực tuyến" : "Ngoại tuyến";
    detail.className = online(friend) ? "presence online" : "presence";
    text.append(name, detail);
    const waiting = incomingChat && privatePeer === friend.user_id;
    if (waiting) {
      const badge = document.createElement("small");
      badge.className = "chat-pending";
      badge.textContent = "Muốn trò chuyện";
      text.append(badge);
    }
    appendUnreadBadge(name, unreadPeers.get(friend.user_id));
    row.append(avatar(friend.username), text);
    const actions = document.createElement("div");
    actions.className = "contact-actions";
    const start = document.createElement("button");
    start.textContent = waiting || unreadPeers.has(friend.user_id) ? "Mở chat" : "Trò chuyện";
    start.setAttribute("aria-label", "Mở trò chuyện với " + friend.username);
    start.onclick = () => openFriendChat(friend.user_id);
    actions.append(start);
    row.append(actions);
    container.append(row);
  }
}

function setFriendFilter(onlyOnline: boolean) {
  onlineOnly = onlyOnline;
  element("all-friends").setAttribute("aria-pressed", String(!onlyOnline));
  element("online-friends").setAttribute("aria-pressed", String(onlyOnline));
  renderFriends();
}

friendSearch.oninput = renderFriends;
element("all-friends").onclick = () => setFriendFilter(false);
element("online-friends").onclick = () => setFriendFilter(true);

function clearFriendResult() {
  accountSearchVersion++;
  friendResults.replaceChildren();
  feedback(friendFeedback);
}

function showAccountSearch(group?: Group, forCreate = false) {
  inviteTargetGroup = group;
  choosingCreateInvitees = forCreate;
  element("friend-dialog-title").textContent = forCreate ? "Chọn người mời"
    : group ? "Mời vào " + group.name : "Thêm bạn";
  friendNameInput.value = "";
  clearFriendResult();
  friendDialog.showModal();
  friendNameInput.focus();
}

element("find-friend").onclick = () => showAccountSearch();
element("pick-create-invitees").onclick = () => showAccountSearch(undefined, true);
element("close-friend").onclick = () => friendDialog.close();
friendNameInput.oninput = clearFriendResult;

element<HTMLFormElement>("find-friend-form").onsubmit = (event) => {
  event.preventDefault();
  const display_name = friendNameInput.value.trim();
  const session = account;
  clearFriendResult();
  const version = accountSearchVersion;
  if (!display_name) return feedback(friendFeedback, "Hãy nhập tên đăng nhập hoặc tên hiển thị.");
  void run(element("submit-friend-search"), friendFeedback, async () => {
    const { users } = await request<{ users: SearchAccount[] }>("search_users", { display_name });
    if (account !== session || !friendDialog.open || version !== accountSearchVersion) return;
    renderAccountResults(users, inviteTargetGroup, version);
  });
};

function renderAccountResults(users: SearchAccount[], group: Group | undefined, version: number) {
  if (!users.length) feedback(friendFeedback, "Không tìm thấy tài khoản.");
  else if (users.length === 20) feedback(friendFeedback, "Đang hiện tối đa 20 kết quả. Nhập thêm tên để thu hẹp.");
  for (const user of users) {
    const card = document.createElement("div");
    card.className = "invite-card";
    const info = document.createElement("div");
    info.className = "invite-info";
    const names = document.createElement("div");
    const displayName = document.createElement("strong");
    displayName.textContent = user.display_name;
    const username = document.createElement("small");
    username.textContent = user.username;
    names.append(displayName, username);
    info.append(avatar(user.display_name), names);
    card.append(info);

    const own = user.user_id === account?.user_id;
    const alreadyFriend = !group && !choosingCreateInvitees && friends.some((friend) => friend.user_id === user.user_id);
    const action = document.createElement(own || alreadyFriend ? "small" : "button");
    action.textContent = own ? "Tài khoản của bạn" : alreadyFriend ? "Đã kết bạn" : "Gửi lời mời";
    if (action instanceof HTMLButtonElement) {
      if (choosingCreateInvitees) {
        action.textContent = createInvitees.has(user.user_id) ? "Bỏ chọn" : "Chọn";
        action.onclick = () => {
          if (createInvitees.has(user.user_id)) createInvitees.delete(user.user_id);
          else createInvitees.set(user.user_id, user);
          action.textContent = createInvitees.has(user.user_id) ? "Bỏ chọn" : "Chọn";
          renderCreateInvitees();
        };
      } else action.onclick = () => void run(action, friendFeedback, async () => {
        if (group) await request("invite_member", { group_id: group.group_id, invitee_id: user.user_id });
        else await request("send_friend_request", { recipient_id: user.user_id });
        if (!friendDialog.open || version !== accountSearchVersion) return;
        const sent = document.createElement("small");
        sent.textContent = "Đã gửi lời mời";
        action.replaceWith(sent);
      });
    }
    card.append(action);
    friendResults.append(card);
  }
}

function peerName(id: number) {
  return friends.find((friend) => friend.user_id === id)?.username ?? "người dùng";
}

/** Chỉ dừng phiên khi đang xem đúng người. Các khung khác chỉ cần đóng. */
function updateChatButtons() {
  const inSession = !!viewedPeer && viewedPeer === privatePeer;
  element("stop-chat").textContent = inSession ? "Dừng trò chuyện" : "Đóng";
  element("open-private-chat").hidden = inSession;
}

/** Khung chat riêng hoạt động độc lập với phiên trò chuyện trực tuyến. */
function showPrivateChat(peer?: number) {
  if (viewedPeer !== peer) privateBody.value = "";
  privateViewVersion++;
  privateBefore = null;
  privateOlder.hidden = true;
  viewedPeer = peer;
  element("private-conversation").hidden = !peer;
  if (peer) {
    element("private-title").textContent = peerName(peer);
    unreadPeers.delete(peer);
    renderPrivateMessages(peer);
  }
  // Đóng chat riêng sẽ hiện lại nhóm đã chọn trước đó.
  if (!peer && active && unreadGroups.delete(active.group_id)) renderMessages();
  element("group-conversation").hidden = !!peer;
  updateChatButtons();
  renderGroups();
}

function openFriendChat(peerId: number) {
  if (!account || viewedPeer === peerId) return;
  if (privatePeer === peerId) incomingChat = false;
  showPrivateChat(peerId);
  renderFriends();
  const version = privateViewVersion;
  void loadPrivateHistory(peerId, null, version).catch((error) => {
    if (version === privateViewVersion) feedback(notice, errorText(error));
  });
}

element("open-private-chat").onclick = () => {
  if (privatePeer) void openFriendChat(privatePeer);
};

element<HTMLButtonElement>("stop-chat").onclick = (event) => {
  const peer = viewedPeer;
  const session = account;
  if (!peer || peer !== privatePeer) {
    showPrivateChat();
    return;
  }
  void run(event.currentTarget as HTMLButtonElement, notice, async () => {
    await request("stop_chat");
    if (account !== session) return;
    if (privatePeer === peer) {
      privatePeer = undefined;
      incomingChat = false;
    }
    if (viewedPeer === peer) showPrivateChat();
    renderFriends();
    feedback(notice, "Đã dừng cuộc trò chuyện.");
  });
};

async function readList<T>(action: string, field: "friends" | "groups" | "invites" | "requests" | "members", data: object = {}) {
  const result: T[] = [];
  let after: number | null = null;
  do {
    const page: { next_after_id: number | null } & Partial<Record<typeof field, T[]>> =
      await request(action, after ? { ...data, after_id: after } : data);
    const items = page[field];
    if (!Array.isArray(items)) throw new Error("Server trả danh sách không hợp lệ.");
    result.push(...items);
    after = page.next_after_id;
  } while (after);
  return result;
}

const membersDialog = element<HTMLDialogElement>("members-dialog");
let membersVersion = 0;
element("close-members").onclick = () => membersDialog.close();
element("open-members").onclick = () => {
  const group = active;
  if (!group || !account) return;
  element("group-members").replaceChildren();
  element("members-group").textContent = group.name;
  element<HTMLDetailsElement>("group-menu").open = false;
  membersDialog.showModal();
  void refreshGroupMembers(group);
};

async function refreshGroupMembers(group: Group) {
  const session = account;
  const version = ++membersVersion;
  const list = element("group-members");
  const status = element("members-feedback");
  try {
    feedback(status, "Đang tải thành viên…");
    const members = await readList<GroupMember>("list_group_members", "members", { group_id: group.group_id });
    if (!session || account !== session || !membersDialog.open || version !== membersVersion) return;
    list.replaceChildren();
    members.sort((a, b) => Number(b.owner) - Number(a.owner)
      || a.display_name.localeCompare(b.display_name, "vi"));
    for (const member of members) {
      const row = document.createElement("div");
      row.className = "contact";
      const names = document.createElement("div");
      const name = document.createElement("strong");
      name.textContent = member.display_name;
      const username = document.createElement("small");
      username.textContent = member.username;
      names.append(name, username);
      row.append(avatar(member.display_name), names);
      if (member.owner) {
        const role = document.createElement("small");
        role.className = "contact-actions";
        role.textContent = "Chủ nhóm";
        row.append(role);
      } else if (members[0]?.owner && members[0].user_id === session.user_id) {
        const actions = document.createElement("div");
        actions.className = "contact-actions";
        const remove = document.createElement("button");
        remove.type = "button";
        remove.className = "danger";
        remove.textContent = "Xóa";
        remove.setAttribute("aria-label", "Xóa " + member.display_name + " (" + member.username + ")");
        remove.onclick = () => showAction("remove_member", { group, member, row });
        actions.append(remove);
        row.append(actions);
      }
      list.append(row);
    }
    feedback(status);
  } catch (error) {
    if (account === session && membersDialog.open && version === membersVersion)
      feedback(status, errorText(error));
  }
}

const profileFeedback = element("profile-feedback");
const profileName = element<HTMLInputElement>("profile-name");
const passwordForm = element<HTMLFormElement>("password-form");

function showAccountName(name: string) {
  element("account-name").textContent = name;
  element("account-avatar").textContent = initials(name);
}

element("open-profile").onclick = (event) => {
  const session = account;
  if (!session) return;
  profileName.value = "";
  element("profile-username").textContent = session.username;
  element<HTMLButtonElement>("save-profile").disabled = true;
  feedback(profileFeedback);
  profileDialog.showModal();
  void run(event.currentTarget as HTMLButtonElement, profileFeedback, async () => {
    const profile = await request<{ display_name: string }>("get_profile");
    if (account !== session || !profileDialog.open) return;
    profileName.value = profile.display_name;
    element<HTMLButtonElement>("save-profile").disabled = false;
  });
};
element("close-profile").onclick = () => profileDialog.close();
profileDialog.onclose = () => passwordForm.reset();

element<HTMLFormElement>("profile-form").onsubmit = (event) => {
  event.preventDefault();
  const session = account;
  const display_name = profileName.value.trim();
  if (!display_name) return feedback(profileFeedback, "Hãy nhập tên hiển thị.");
  void run(element("save-profile"), profileFeedback, async () => {
    const profile = await request<{ display_name: string }>("update_profile", { display_name });
    if (account !== session) return;
    showAccountName(profile.display_name);
    feedback(notice, "Đã lưu tên hiển thị.");
  });
};

passwordForm.onsubmit = (event) => {
  event.preventDefault();
  const current_password = element<HTMLInputElement>("current-password").value;
  const new_password = element<HTMLInputElement>("new-password").value;
  const bytes = new TextEncoder().encode(new_password).length;
  if (bytes < 8 || bytes > 128) return feedback(profileFeedback, "Mật khẩu mới cần từ 8 đến 128 byte.");
  void run(element("save-password"), profileFeedback, async () => {
    await request("change_password", { current_password, new_password });
    passwordForm.reset();
    feedback(notice, "Đã đổi mật khẩu.");
  });
};

async function refreshFriendRequests() {
  const session = account;
  const version = ++friendRequestsVersion;
  const status = element("friend-requests-feedback");
  try {
    const requests = await readList<FriendRequest>("list_friend_requests", "requests");
    if (account !== session || version !== friendRequestsVersion) return;
    element("open-friend-requests").textContent = requests.length
      ? "Lời mời kết bạn (" + requests.length + ")" : "Lời mời kết bạn";
    renderFriendRequests(requests);
  } catch (error) {
    if (account === session && version === friendRequestsVersion) feedback(status, errorText(error));
  }
}

function renderFriendRequests(requests: FriendRequest[]) {
  const list = element("friend-requests");
  const status = element("friend-requests-feedback");
  list.replaceChildren();
  feedback(status, requests.length ? "" : "Chưa có lời mời kết bạn.");
  for (const item of requests) {
    const card = document.createElement("div");
    card.className = "invite-card";
    const info = document.createElement("div");
    info.className = "invite-info";
    info.append(avatar(item.username), item.username);
    const actions = document.createElement("div");
    actions.className = "invite-actions";
    for (const accept of [false, true]) {
      const button = document.createElement("button");
      button.textContent = accept ? "Chấp nhận" : "Từ chối";
      if (accept) button.className = "primary";
      button.onclick = () => {
        const session = account;
        void run(button, status, async () => {
          const other = [...actions.querySelectorAll("button")].find((item) => item !== button)!;
          other.disabled = true;
          try {
            await request("reply_friend_request", { requester_id: item.requester_id, accept });
            if (account !== session) return;
            card.remove();
            await Promise.all([refreshFriendRequests(), refreshLists()]);
          } finally {
            other.disabled = false;
          }
        });
      };
      actions.append(button);
    }
    card.append(info, actions);
    list.append(card);
  }
}

element("open-friend-requests").onclick = () => {
  friendRequestsDialog.showModal();
  void refreshFriendRequests();
};
element("close-friend-requests").onclick = () => friendRequestsDialog.close();

/** Dọn đúng người vừa hủy bạn ở cả hai phía, giữ lịch sử và các phiên khác. */
function removeFriendLocally(peer: number) {
  friends = friends.filter((friend) => friend.user_id !== peer);
  presence.delete(peer);
  unreadPeers.delete(peer);
  if (privatePeer === peer) {
    privatePeer = undefined;
    incomingChat = false;
  }
  if (removingFriend?.user_id === peer) {
    removingFriend = undefined;
    removeFriendDialog.close();
  }
  renderFriends();
}

element("remove-friend").onclick = () => {
  removingFriend = friends.find((friend) => friend.user_id === viewedPeer);
  if (!removingFriend) return;
  element("remove-friend-copy").textContent = "Hủy kết bạn với " + removingFriend.username + "?";
  feedback(element("remove-friend-error"));
  removeFriendDialog.showModal();
};
element("cancel-remove-friend").onclick = () => removeFriendDialog.close();
element("confirm-remove-friend").onclick = (event) => {
  const friend = removingFriend;
  const session = account;
  if (!friend || !session) return;
  void run(event.currentTarget as HTMLButtonElement, element("remove-friend-error"), async () => {
    await request("remove_friend", { friend_id: friend.user_id });
    if (account !== session) return;
    removeFriendLocally(friend.user_id);
    feedback(notice, "Đã hủy kết bạn với " + friend.username + ".");
  });
};

element("start-private-session").onclick = (event) => {
  const peer = viewedPeer;
  const session = account;
  if (!peer || !session || privatePeer) return;
  void run(event.currentTarget as HTMLButtonElement, notice, async () => {
    await request("start_chat", { peer_id: peer });
    if (account !== session || !friends.some(friend => friend.user_id === peer)) return;
    privatePeer = peer;
    incomingChat = false;
    renderFriends();
  });
};

async function refreshLists() {
  const current = account;
  const [updatedGroups, updatedFriends] = await Promise.all([
    readList<Group>("list_groups", "groups"),
    readList<Friend>("list_friends", "friends"),
  ]);
  if (account !== current) return;
  groups = updatedGroups;
  for (const group of groups) removedGroups.delete(group.group_id);
  friends = updatedFriends;
  if (active) {
    const currentGroup = groups.find((group) => group.group_id === active?.group_id);
    if (currentGroup) {
      active = currentGroup;
      updateHeader();
    } else selectGroup(undefined);
  }
  renderGroups();
  renderFriends();
}

function updateHeader() {
  element("chat-title").textContent = active?.name ?? "Trò chuyện";
  element("group-menu").hidden = !active;
  element("composer").hidden = !active;
}

function selectGroup(group: Group | undefined) {
  active = group;
  if (group) showPrivateChat();
  beforeId = null;
  historyVersion++;
  bodyInput.value = "";
  updateHeader();
  renderGroups();
  renderMessages();
  if (group) void loadHistory(group.group_id, null, historyVersion).catch((error) => feedback(notice, errorText(error)));
}

function addMessages(groupId: number, messages: ChatMessage[]) {
  const current = savedMessages.get(groupId) ?? new Map<number, ChatMessage>();
  for (const message of messages) current.set(message.message_id, message);
  savedMessages.set(groupId, current);
}

async function loadHistory(groupId: number, before: number | null, version: number) {
  const data = before ? { group_id: groupId, before_id: before } : { group_id: groupId };
  const page = await request<{ messages: ChatMessage[]; next_before_id: number | null }>("group_history", data);
  if (historyVersion !== version) return;
  beforeId = page.next_before_id;
  const previousHeight = thread.scrollHeight;
  const previousTop = thread.scrollTop;
  addMessages(groupId, page.messages);
  renderMessages();
  if (before) thread.scrollTop = previousTop + thread.scrollHeight - previousHeight;
  else thread.scrollTop = thread.scrollHeight;
}

function renderMessages() {
  const list = active ? [...(savedMessages.get(active.group_id)?.values() ?? [])] : [];
  list.sort((a, b) => a.message_id - b.message_id);
  element("older").hidden = !beforeId;
  const empty = element("empty");
  empty.hidden = list.length > 0;
  empty.querySelector("h2")!.textContent = active ? "Chưa có tin nhắn" : "Chưa chọn nhóm";
  empty.querySelector("p")!.textContent = active ? "Gửi tin nhắn đầu tiên cho nhóm." : "Chọn một nhóm ở bên trái hoặc tạo nhóm mới.";
  renderBubbles(element("messages"), list);
}

function addPrivateMessages(peer: number, messages: ChatMessage[]) {
  const current = privateMessages.get(peer) ?? new Map<number, ChatMessage>();
  for (const message of messages) current.set(message.message_id, message);
  privateMessages.set(peer, current);
}

/** Khi tải thêm, bỏ qua các trang đã nhận đủ qua sự kiện tin nhắn offline. */
async function loadPrivateHistory(peer: number, before: number | null, version: number) {
  let cursor = before;
  for (;;) {
    const data = { peer_id: peer, before_id: cursor ?? undefined };
    const page = await request<{ messages: ChatMessage[]; next_before_id: number | null }>("private_history", data);
    if (version !== privateViewVersion) return;

    const known = privateMessages.get(peer);
    const hasNew = page.messages.some(message => !known?.has(message.message_id));
    const next = page.next_before_id;
    // Chỉ hỏi tiếp khi mốc ID giảm và cả trang đã có trong bộ nhớ.
    if (cursor && next && next < cursor && !hasNew) {
      cursor = next;
      continue;
    }
    privateBefore = cursor && next && next >= cursor ? null : next;
    addPrivateMessages(peer, page.messages);
    break;
  }
  const height = privateThread.scrollHeight;
  const top = privateThread.scrollTop;
  privateOlder.hidden = !privateBefore;
  renderPrivateMessages(peer);
  privateThread.scrollTop = before ? top + privateThread.scrollHeight - height : privateThread.scrollHeight;
}

function renderPrivateMessages(peer: number) {
  const list = [...(privateMessages.get(peer)?.values() ?? [])];
  list.sort((a, b) => a.message_id - b.message_id);
  element("private-empty").hidden = list.length > 0;
  renderBubbles(element("private-messages"), list, true);
}

/** Dùng chung cách hiển thị nội dung dạng văn bản cho tin nhóm và tin riêng. */
function renderBubbles(container: HTMLElement, list: ChatMessage[], isPrivate = false) {
  container.replaceChildren();
  for (const message of list) {
    const row = document.createElement("article");
    const own = message.sender_id === account?.user_id;
    row.className = own ? "bubble own" : "bubble";
    const meta = document.createElement("small");
    const name = own ? "Bạn" : friends.find((f) => f.user_id === message.sender_id)?.username ?? "Thành viên";
    meta.textContent = name + " • " + new Date(message.created_at * 1000).toLocaleString("vi-VN", {
      day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit",
    });
    if (isPrivate && own && deliveredPrivate.has(message.message_id)) meta.textContent += " • Đã chuyển";
    else if (isPrivate && own && storedPrivate.has(message.message_id)) meta.textContent += " • Đã gửi";
    const content = document.createElement("p");
    content.textContent = message.body;
    row.append(meta, content);
    container.append(row);
  }
}

privateOlder.onclick = () => {
  if (!viewedPeer || !privateBefore) return;
  void run(privateOlder, notice, () => loadPrivateHistory(viewedPeer!, privateBefore, privateViewVersion));
};

element("older").onclick = (event) => {
  if (!active || !beforeId) return;
  const groupId = active.group_id;
  void run(event.currentTarget as HTMLButtonElement, notice, () => loadHistory(groupId, beforeId, historyVersion));
};
element("refresh").onclick = (event) => {
  const button = event.currentTarget as HTMLButtonElement;
  if (!matchMedia("(prefers-reduced-motion: reduce)").matches)
    button.firstElementChild?.animate([{ transform: "rotate(0deg)" }, { transform: "rotate(360deg)" }],
      { duration: 420, easing: "ease-out" });
  void run(button, notice, async () => {
    await Promise.all([refreshLists(), refreshInvites(), refreshFriendRequests()]);
  });
};
groupSearch.oninput = renderGroups;

function sendOnEnter(event: KeyboardEvent) {
  if (event.key !== "Enter" || event.shiftKey || event.isComposing) return;
  event.preventDefault();
  const input = event.currentTarget as HTMLTextAreaElement;
  if (!event.repeat && input.value.trim()) input.form?.requestSubmit();
}

bodyInput.onkeydown = sendOnEnter;
privateBody.onkeydown = sendOnEnter;

element<HTMLFormElement>("private-composer").onsubmit = (event) => {
  event.preventDefault();
  const peer = viewedPeer;
  const sender = account;
  const version = privateViewVersion;
  const body = privateBody.value;
  if (!peer || !sender) return;
  if (!body.trim() || new TextEncoder().encode(body).length > 4096) {
    feedback(notice, "Tin nhắn cần có nội dung và tối đa 4096 byte.");
    return;
  }
  const button = (event.currentTarget as HTMLFormElement).querySelector<HTMLButtonElement>("button")!;
  void run(button, notice, async () => {
    const { message_id, created_at } = await request<{ message_id: number; created_at: number }>(
      "send_private_message", { recipient_id: peer, body });
    if (account !== sender) return;
    storedPrivate.add(message_id);
    addPrivateMessages(peer, [{ message_id, body, sender_id: sender.user_id, created_at }]);
    if (viewedPeer !== peer) return;
    if (privateViewVersion === version && privateBody.value === body) privateBody.value = "";
    renderPrivateMessages(peer);
    privateThread.scrollTop = privateThread.scrollHeight;
  });
};

element<HTMLFormElement>("composer").onsubmit = (event) => {
  event.preventDefault();
  if (!active || !account) return;
  const group = active.group_id;
  const sender = account;
  const body = bodyInput.value;
  if (!body.trim() || new TextEncoder().encode(body).length > 4096) {
    feedback(notice, "Tin nhắn cần có nội dung và tối đa 4096 byte.");
    return;
  }
  const button = (event.currentTarget as HTMLFormElement).querySelector<HTMLButtonElement>("button")!;
  void run(button, notice, async () => {
    const { message_id } = await request<{ message_id: number }>("send_group_message", { group_id: group, body });
    if (account !== sender || removedGroups.has(group)) return;
    addMessages(group, [{ message_id, body, sender_id: sender.user_id, created_at: Math.floor(Date.now() / 1000) }]);
    if (active?.group_id === group) {
      if (bodyInput.value === body) bodyInput.value = "";
      renderMessages();
      thread.scrollTop = thread.scrollHeight;
    }
  });
};

/** ACK xác nhận client đã nhận tin, độc lập với việc người dùng đã đọc hay chưa. */
function acknowledge(messageId: number) {
  const session = account;
  void request("ack_message", { message_id: messageId }).catch((error) => {
    if (session === account) feedback(notice, errorText(error));
  });
}

/** Tin giao lại dùng cùng ID. Luôn gửi lại ACK kể cả khi đã có tin trong bộ nhớ. */
function handleEvent(event: ServerEvent) {
  if (!account) {
    loginEvents?.push(event);
    return;
  }
  if (event.action === "private_message") {
    const message = event.data;
    if (message.recipient_id !== account.user_id) return;
    const peer = message.sender_id;
    if (!privateMessages.get(peer)?.has(message.message_id)) {
      addPrivateMessages(peer, [message]);
      if (viewedPeer === peer) {
        const atBottom = privateThread.scrollHeight - privateThread.scrollTop - privateThread.clientHeight < 80;
        renderPrivateMessages(peer);
        if (atBottom) privateThread.scrollTop = privateThread.scrollHeight;
      } else {
        unreadPeers.set(peer, (unreadPeers.get(peer) ?? 0) + 1);
        renderFriends();
      }
    }
    acknowledge(message.message_id);
    return;
  }
  if (event.action === "message_delivered") {
    deliveredPrivate.add(event.data.message_id);
    if (viewedPeer === event.data.recipient_id) renderPrivateMessages(viewedPeer);
    return;
  }
  if (event.action === "chat_started") {
    privatePeer = event.data.peer_id;
    incomingChat = viewedPeer !== privatePeer;
    renderFriends();
  }
  if (event.action === "chat_ended" && privatePeer === event.data.peer_id) {
    privatePeer = undefined;
    incomingChat = false;
    renderFriends();
    const reason = event.data.reason === "stopped" ? " đã dừng trò chuyện."
      : event.data.reason === "logout" ? " đã đăng xuất." : " đã mất kết nối.";
    feedback(notice, peerName(evenjhjhjhhjhhjhjhjhhjhjhjjhjjjhjhjht.data.peer_id) + reason);
  }
  if (event.action === "group_invite") {
    void refreshInvites();
  }
  if (event.action === "group_changed") {
    const { group_id, change, user_id } = event.data;
    if (change === "removed" && user_id === account.user_id) {
      removedGroups.add(group_id);
      savedMessages.delete(group_id);
      unreadGroups.delete(group_id);
      groups = groups.filter((group) => group.group_id !== group_id);
      if (active?.group_id === group_id) {
        membersDialog.close();
        if (actionGroup?.group_id === group_id) dialog.close();
        if (inviteTargetGroup?.group_id === group_id) friendDialog.close();
        selectGroup(undefined);
        feedback(notice, "Bạn đã bị xóa khỏi nhóm.");
      } else renderGroups();
    }
    const session = account;
    void refreshLists().then(() => {
      if (account === session && membersDialog.open && active?.group_id === group_id)
        void refreshGroupMembers(active);
    }).catch((error) => {
      if (account === session) feedback(notice, errorText(error));
    });
    return;
  }
  if (event.action === "friend_request") void refreshFriendRequests();
  if (event.action === "friend_declined") feedback(notice, "Lời mời kết bạn của bạn đã bị từ chối.");
  if (event.action === "friend_removed") {
    const name = peerName(event.data.user_id);
    removeFriendLocally(event.data.user_id);
    feedback(notice, name + " đã hủy kết bạn với bạn.");
  }
  if (event.action === "friend_accepted") {
    const session = account;
    void refreshLists().catch((error) => {
      if (account === session) feedback(notice, errorText(error));
    });
  }
  if (event.action === "presence") {
    presence.set(event.data.user_id, event.data.online);
    renderFriends();
  }
  if (event.action === "group_message") {
    const { group_id, message_id } = event.data;
    if (removedGroups.has(group_id) || savedMessages.get(group_id)?.has(message_id)) {
      acknowledge(event.data.message_id);
      return;
    }
    addMessages(event.data.group_id, [event.data]);
    acknowledge(event.data.message_id);
    if (!viewedPeer && active?.group_id === group_id) {
      const atBottom = thread.scrollHeight - thread.scrollTop - thread.clientHeight < 80;
      renderMessages();
      if (atBottom) thread.scrollTop = thread.scrollHeight;
    } else {
      unreadGroups.set(group_id, (unreadGroups.get(group_id) ?? 0) + 1);
      renderGroups();
    }
  }
}
chat.onEvent(handleEvent);
chat.onClose(() => {
  endSession();
  feedback(notice, "Phiên làm việc đã kết thúc. Vui lòng đăng nhập lại.");
});

type GroupAction = "create_group" | "remove_member" | "leave_group";
const dialog = element<HTMLDialogElement>("action-dialog");
const dialogValue = element<HTMLInputElement>("dialog-value");
const dialogError = element("dialog-error");
const confirmButton = element<HTMLButtonElement>("confirm");
let selectedAction: GroupAction;
let actionGroup: Group | undefined;
let memberRemoval: { group: Group; member: GroupMember; row: HTMLElement } | undefined;
const actions = {
  create_group: ["Tạo nhóm", "Tên nhóm", "Tên có thể dài tối đa 80 ký tự.", "Tạo nhóm"],
  remove_member: ["Xóa thành viên", "", "", "Xóa thành viên"],
  leave_group: ["Rời nhóm", "Tên đăng nhập của người kế nhiệm", "Chủ nhóm cần chọn một thành viên đang ở trong nhóm.", "Rời nhóm"],
};

function renderCreateInvitees() {
  const names = [...createInvitees.values()].map((user) => user.display_name + " (" + user.username + ")");
  feedback(element("selected-invitees"), names.join(", "));
}

function showAction(action: GroupAction, removal?: typeof memberRemoval, needsSuccessor = false) {
  selectedAction = action;
  memberRemoval = removal;
  actionGroup = removal?.group ?? active;
  const [title, label, help, submit] = actions[action];
  const needsInput = action === "create_group" || needsSuccessor;
  element("create-invitees").hidden = action !== "create_group";
  if (action === "create_group") {
    createInvitees.clear();
    renderCreateInvitees();
  }
  element("dialog-title").textContent = title;
  element("field-label").textContent = label;
  element("dialog-help").textContent = removal
    ? "Xóa " + removal.member.display_name + " (" + removal.member.username + ") khỏi nhóm?"
    : needsInput ? help : active?.owner_id === account?.user_id
      ? "Bạn là người cuối cùng. Rời đi sẽ kết thúc nhóm." : "Bạn có thể tham gia lại nếu được mời.";
  element("dialog-label").hidden = !needsInput;
  dialogValue.required = needsInput;
  dialogValue.value = "";
  dialogValue.type = "text";
  dialogValue.maxLength = action === "create_group" ? 80 : 128;
  confirmButton.textContent = submit;
  element<HTMLDetailsElement>("group-menu").open = false;
  feedback(dialogError);
  dialog.showModal();
  if (needsInput) dialogValue.focus();
}

async function submitAction() {
  const action = selectedAction;
  if (action === "remove_member" && memberRemoval) {
    const { group, member, row } = memberRemoval;
    const session = account;
    await request("remove_member", { group_id: group.group_id, member_id: member.user_id });
    if (account !== session) return;
    row.remove();
    dialog.close();
    feedback(notice, "Đã xóa " + member.display_name + " khỏi nhóm.");
    return;
  }
  const group = actionGroup;
  const session = account;
  const invitees = [...createInvitees.values()];
  const value = dialogValue.value.trim();
  const data: Record<string, string | number | boolean> = {};
  if (dialogValue.required && !value) throw new Error("Hãy điền thông tin trước khi xác nhận.");
  if (action === "create_group") data.name = value;
  else {
    data.group_id = group!.group_id;
    if (dialogValue.required) {
      const member = await request<Account>("find_user", { username: value });
      data.successor_id = member.user_id;
    }
  }
  const result = await request<{ group_id?: number }>(action, data);
  if (account !== session) return;
  dialog.close();
  if (action === "leave_group" && group) {
    removedGroups.add(group.group_id);
    savedMessages.delete(group.group_id);
    unreadGroups.delete(group.group_id);
    groups = groups.filter((item) => item.group_id !== group.group_id);
    if (active?.group_id === group.group_id) selectGroup(undefined);
  }
  feedback(notice, "Đã cập nhật nhóm.");
  try {
    const opened = result.group_id;
    if (action === "create_group" && opened && invitees.length) {
      const outcomes = await Promise.allSettled(invitees.map((user) =>
        request("invite_member", { group_id: opened, invitee_id: user.user_id })));
      if (account !== session) return;
      const failed = invitees.filter((_, index) => outcomes[index].status === "rejected");
      feedback(notice, failed.length
        ? "Đã tạo nhóm. Chưa gửi được lời mời cho " + failed.map((user) => user.username).join(", ") + "."
        : "Đã tạo nhóm và gửi " + invitees.length + " lời mời.");
    }
    await refreshLists();
    if (opened) selectGroup(groups.find((item) => item.group_id === opened));
  } catch (error) { feedback(notice, errorText(error)); }
}

element("new-group").onclick = () => showAction("create_group");
element("leave").onclick = (event) => {
  const group = active;
  const session = account;
  if (!group || !session) return;
  if (group.owner_id !== session.user_id) {
    showAction("leave_group");
    return;
  }
  void run(event.currentTarget as HTMLButtonElement, notice, async () => {
    const { members } = await request<{ members: GroupMember[] }>("list_group_members", { group_id: group.group_id });
    if (account === session && active?.group_id === group.group_id)
      showAction("leave_group", undefined, members.some((member) => member.user_id !== session.user_id));
  });
};
element("invite").onclick = () => {
  if (!active) return;
  element<HTMLDetailsElement>("group-menu").open = false;
  showAccountSearch(active);
};
const inbox = element<HTMLDialogElement>("invite-inbox");

async function refreshInvites() {
  if (!account) return;
  const version = ++inviteVersion;
  const status = element("inbox-status");
  feedback(element("inbox-error"));
  if (!incomingInvites.size) status.textContent = "Đang tải lời mời…";
  try {
    const invites = await readList<GroupInvite>("list_group_invites", "invites");
    if (version !== inviteVersion) return;
    incomingInvites.clear();
    for (const invite of invites) incomingInvites.set(invite.group_id, invite);
    status.textContent = "Chưa có lời mời";
    renderInvites();
  } catch (error) {
    if (version !== inviteVersion) return;
    status.textContent = "Chưa tải được lời mời";
    feedback(element("inbox-error"), errorText(error));
  }
}

function renderInvites() {
  const list = element("incoming-invites");
  list.replaceChildren();
  element("inbox-state").hidden = incomingInvites.size > 0;
  element("inbox-label").textContent = incomingInvites.size
    ? "Lời mời đến (" + incomingInvites.size + ")" : "Lời mời đến";
  for (const invite of incomingInvites.values()) {
    const card = document.createElement("article");
    card.className = "invite-card";
    const info = document.createElement("div");
    info.className = "invite-info";
    const text = document.createElement("div");
    const name = document.createElement("strong");
    name.textContent = invite.group_name;
    const inviter = document.createElement("small");
    inviter.textContent = "Người mời: " + invite.inviter_username;
    text.append(name, inviter);
    info.append(avatar(invite.group_name), text);

    const buttons = document.createElement("div");
    buttons.className = "invite-actions";
    const decline = document.createElement("button");
    const accept = document.createElement("button");
    decline.textContent = "Từ chối";
    accept.textContent = "Chấp nhận";
    accept.className = "primary";
    const reply = (button: HTMLButtonElement, other: HTMLButtonElement, agreed: boolean) => {
      void run(button, element("inbox-error"), async () => {
        other.disabled = true;
        try {
          await request("reply_group_invite", { group_id: invite.group_id, accept: agreed });
          inviteVersion++;
          incomingInvites.delete(invite.group_id);
          renderInvites();
          void refreshInvites();
          if (agreed) {
            inbox.close();
            try {
              await refreshLists();
              selectGroup(groups.find((group) => group.group_id === invite.group_id));
            } catch (error) { feedback(notice, errorText(error)); }
          }
        } finally { other.disabled = false; }
      });
    };
    decline.onclick = () => reply(decline, accept, false);
    accept.onclick = () => reply(accept, decline, true);
    buttons.append(decline, accept);
    card.append(info, buttons);
    list.append(card);
  }
}
element("open-inbox").onclick = () => {
  feedback(element("inbox-error"));
  renderInvites();
  inbox.showModal();
  void refreshInvites();
};
element("close-inbox").onclick = () => inbox.close();
element("cancel").onclick = () => dialog.close();
element<HTMLFormElement>("action-form").onsubmit = (event) => {
  event.preventDefault();
  void run(confirmButton, dialogError, submitAction);
};
