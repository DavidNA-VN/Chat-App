type Account = { user_id: number; username: string };
type Friend = Account & { online: boolean };
type Group = { group_id: number; name: string; owner_id: number };
type ChatMessage = { message_id: number; sender_id: number; body: string; created_at: number };
type GroupInvite = { group_id: number; group_name: string; inviter_username: string };
type ServerEvent =
  | { action: "presence"; data: { user_id: number; online: boolean } }
  | { action: "group_invite" }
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

function feedback(target: HTMLElement, text = "") {
  target.textContent = text;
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

const notice = element("notice");
const authForm = element<HTMLFormElement>("auth");
const groupSearch = element<HTMLInputElement>("group-search");
const friendSearch = element<HTMLInputElement>("friend-search");
const friendDialog = element<HTMLDialogElement>("friend-dialog");
const friendUsername = element<HTMLInputElement>("friend-username");
const friendFeedback = element("friend-feedback");
const friendResult = element("friend-result");
const sendFriend = element<HTMLButtonElement>("send-friend-request");
const bodyInput = element<HTMLTextAreaElement>("body");
const thread = element("thread");
let account: Account | undefined;
let active: Group | undefined;
let groups: Group[] = [];
let friends: Friend[] = [];
let onlineOnly = false;
let foundFriend: Account | undefined;
let registering = false;
let beforeId: number | null = null;
let privatePeer: number | undefined;
let viewedPeer: number | undefined; // Có thể xem tin đã nhận khi người gửi offline.
let incomingChat = false;
let switchingChat = false;
let historyVersion = 0;
const savedMessages = new Map<number, Map<number, ChatMessage>>();
const privateMessages = new Map<number, Map<number, ChatMessage>>();
const unreadPeers = new Set<number>();
let loginEvents: ServerEvent[] | undefined;
const presence = new Map<number, boolean>();
const incomingInvites = new Map<number, GroupInvite>();
let inviteVersion = 0;

function endSession() {
  account = undefined;
  active = undefined;
  privatePeer = undefined;
  incomingChat = false;
  showPrivateChat();
  historyVersion++;
  groups = [];
  friends = [];
  savedMessages.clear();
  privateMessages.clear();
  unreadPeers.clear();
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
    catch { throw new Error("Chưa thể mở Trạm. Vui lòng thử lại."); }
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
    element("account-name").textContent = account.username;
    element("account-avatar").textContent = initials(account.username);
    element("entry").hidden = true;
    element("workspace").hidden = false;
    element("app-topbar").hidden = false;
    element("logout").hidden = false;
    feedback(notice);
    selectGroup(undefined);
    for (const event of waiting) handleEvent(event);
    renderFriends();
    void refreshInvites();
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
  element("private-chat").hidden = !privatePeer;
  element("private-peer").textContent = privatePeer
    ? incomingChat ? peerName(privatePeer) + " muốn trò chuyện" : "Đang trò chuyện với " + peerName(privatePeer)
    : "";
  if (viewedPeer) element("private-title").textContent = peerName(viewedPeer);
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
    if (waiting || unreadPeers.has(friend.user_id)) {
      const badge = document.createElement("small");
      badge.className = "chat-pending";
      badge.textContent = unreadPeers.has(friend.user_id) ? "Có tin mới" : "Muốn trò chuyện";
      text.append(badge);
    }
    row.append(avatar(friend.username), text);
    const preview = privateMessages.has(friend.user_id) && privatePeer !== friend.user_id
      && (!online(friend) || unreadPeers.has(friend.user_id));
    if (preview || online(friend) || privatePeer === friend.user_id) {
      const actions = document.createElement("div");
      actions.className = "contact-actions";
      const start = document.createElement("button");
      start.textContent = preview ? "Xem tin" : waiting ? "Mở chat" : "Trò chuyện";
      start.setAttribute("aria-label", "Mở trò chuyện với " + friend.username);
      start.onclick = () => {
        if (switchingChat) return;
        if (preview) {
          showPrivateChat(friend.user_id);
          renderFriends();
        } else void run(start, notice, () => openFriendChat(friend.user_id));
      };
      actions.append(start);
      row.append(actions);
    }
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
  foundFriend = undefined;
  friendResult.hidden = true;
  feedback(friendFeedback);
}

element("find-friend").onclick = () => {
  friendUsername.value = "";
  clearFriendResult();
  friendDialog.showModal();
  friendUsername.focus();
};
element("close-friend").onclick = () => friendDialog.close();
friendUsername.oninput = clearFriendResult;

element<HTMLFormElement>("find-friend-form").onsubmit = (event) => {
  event.preventDefault();
  const username = friendUsername.value.trim();
  const session = account;
  foundFriend = undefined;
  friendResult.hidden = true;
  if (!username) return feedback(friendFeedback, "Hãy nhập tên đăng nhập.");
  void run(element("submit-friend-search"), friendFeedback, async () => {
    const result = await request<Account>("find_user", { username });
    if (account !== session || !friendDialog.open || friendUsername.value.trim() !== username) return;
    foundFriend = result;
    element("friend-result-name").replaceChildren(avatar(result.username), result.username);
    friendResult.hidden = false;
    sendFriend.hidden = true;
    if (result.user_id === account?.user_id) feedback(friendFeedback, "Đây là tài khoản của bạn.");
    else if (friends.some((friend) => friend.user_id === result.user_id))
      feedback(friendFeedback, "Hai bạn đã kết bạn.");
    else sendFriend.hidden = false;
  });
};

sendFriend.onclick = () => {
  const result = foundFriend;
  if (!result) return;
  void run(sendFriend, friendFeedback, async () => {
    await request("send_friend_request", { recipient_id: result.user_id });
    if (foundFriend !== result) return;
    sendFriend.hidden = true;
    feedback(friendFeedback, "Đã gửi lời mời cho " + result.username + ".");
  });
};

function peerName(id: number) {
  return friends.find((friend) => friend.user_id === id)?.username ?? "người dùng";
}

/** Xem tin chờ không bắt buộc mở phiên online hoặc dừng phiên với người khác. */
function showPrivateChat(peer?: number) {
  viewedPeer = peer;
  element("private-conversation").hidden = !peer;
  if (peer) {
    unreadPeers.delete(peer);
    renderPrivateMessages(peer);
    element("stop-chat").textContent = peer === privatePeer ? "Dừng trò chuyện" : "Đóng";
  }
  element("group-conversation").hidden = !!peer;
  element("open-private-chat").hidden = !!peer && peer === privatePeer;
  renderGroups();
}

async function openFriendChat(peerId: number) {
  const session = account;
  if (!session || switchingChat) return;
  switchingChat = true;
  try {
    if (privatePeer !== peerId) {
      if (privatePeer) {
        await request("stop_chat");
        if (account !== session) return;
        privatePeer = undefined;
        incomingChat = false;
        showPrivateChat();
        renderFriends();
      }
      await request("start_chat", { peer_id: peerId });
      if (account !== session) return;
      privatePeer = peerId;
    }
    incomingChat = false;
    showPrivateChat(peerId);
    renderFriends();
  } finally {
    switchingChat = false;
  }
}

element("open-private-chat").onclick = () => {
  if (privatePeer) void openFriendChat(privatePeer);
};

element<HTMLButtonElement>("stop-chat").onclick = (event) => {
  if (switchingChat) return;
  if (viewedPeer !== privatePeer) {
    showPrivateChat();
    return;
  }
  void run(event.currentTarget as HTMLButtonElement, notice, async () => {
    await request("stop_chat");
    privatePeer = undefined;
    incomingChat = false;
    showPrivateChat();
    renderFriends();
    feedback(notice, "Đã dừng cuộc trò chuyện.");
  });
};

async function readList<T>(action: string, field: "friends" | "groups" | "invites") {
  const result: T[] = [];
  let after: number | null = null;
  do {
    const page: { next_after_id: number | null } & Partial<Record<typeof field, T[]>> =
      await request(action, after ? { after_id: after } : {});
    const items = page[field];
    if (!Array.isArray(items)) throw new Error("Server trả danh sách không hợp lệ.");
    result.push(...items);
    after = page.next_after_id;
  } while (after);
  return result;
}

async function refreshLists() {
  const current = account;
  const [updatedGroups, updatedFriends] = await Promise.all([
    readList<Group>("list_groups", "groups"),
    readList<Friend>("list_friends", "friends"),
  ]);
  if (account !== current) return;
  groups = updatedGroups;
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
  element("chat-meta").hidden = !active;
  element("chat-meta").textContent = active ? (active.owner_id === account?.user_id
    ? "Bạn là chủ nhóm" : "Thành viên") : "Chọn một nhóm để bắt đầu";
  element("group-menu").hidden = !active;
  element("composer").hidden = !active;
  element("remove").hidden = active?.owner_id !== account?.user_id;
}

function selectGroup(group: Group | undefined) {
  if (group) showPrivateChat();
  active = group;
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

/** Hiển thị tin đã nhận trong phiên, không tự chuyển cuộc trò chuyện. */
function renderPrivateMessages(peer: number) {
  const list = [...(privateMessages.get(peer)?.values() ?? [])];
  element("private-empty").hidden = list.length > 0;
  renderBubbles(element("private-messages"), list);
}

/** Dùng chung cách hiển thị nội dung dạng văn bản cho tin nhóm và tin riêng. */
function renderBubbles(container: HTMLElement, list: ChatMessage[]) {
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
    const content = document.createElement("p");
    content.textContent = message.body;
    row.append(meta, content);
    container.append(row);
  }
}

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
    await Promise.all([refreshLists(), refreshInvites()]);
  });
};
groupSearch.oninput = renderGroups;

bodyInput.onkeydown = (event) => {
  if (event.key !== "Enter" || event.shiftKey || event.isComposing) return;
  event.preventDefault();
  if (!event.repeat && bodyInput.value.trim()) bodyInput.form?.requestSubmit();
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
    if (account !== sender) return;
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
    const messages = privateMessages.get(peer) ?? new Map<number, ChatMessage>();
    if (!messages.has(message.message_id)) {
      messages.set(message.message_id, message);
      privateMessages.set(peer, messages);
      if (viewedPeer === peer) {
        renderPrivateMessages(peer);
      } else if (!unreadPeers.has(peer)) {
        unreadPeers.add(peer);
        renderFriends();
      }
    }
    acknowledge(message.message_id);
    return;
  }
  if (event.action === "chat_started") {
    privatePeer = event.data.peer_id;
    incomingChat = true;
    renderFriends();
  }
  if (event.action === "chat_ended" && privatePeer === event.data.peer_id) {
    privatePeer = undefined;
    incomingChat = false;
    if (viewedPeer === event.data.peer_id) showPrivateChat();
    renderFriends();
    const reason = event.data.reason === "stopped" ? " đã dừng trò chuyện."
      : event.data.reason === "logout" ? " đã đăng xuất." : " đã mất kết nối.";
    feedback(notice, peerName(event.data.peer_id) + reason);
  }
  if (event.action === "group_invite") {
    void refreshInvites();
  }
  if (event.action === "presence") {
    presence.set(event.data.user_id, event.data.online);
    renderFriends();
  }
  if (event.action === "group_message") {
    addMessages(event.data.group_id, [event.data]);
    acknowledge(event.data.message_id);
    if (active?.group_id === event.data.group_id) {
      const atBottom = thread.scrollHeight - thread.scrollTop - thread.clientHeight < 80;
      renderMessages();
      if (atBottom) thread.scrollTop = thread.scrollHeight;
    }
  }
}
chat.onEvent(handleEvent);
chat.onClose(() => {
  endSession();
  feedback(notice, "Phiên làm việc đã kết thúc. Vui lòng đăng nhập lại.");
});

type GroupAction = "create_group" | "invite_member" | "remove_member" | "leave_group";
const dialog = element<HTMLDialogElement>("action-dialog");
const dialogValue = element<HTMLInputElement>("dialog-value");
const dialogError = element("dialog-error");
const confirmButton = element<HTMLButtonElement>("confirm");
let selectedAction: GroupAction;
let actionGroup: Group | undefined;
const actions = {
  create_group: ["Tạo nhóm", "Tên nhóm", "Tên có thể dài tối đa 80 ký tự.", "Tạo nhóm"],
  invite_member: ["Mời thành viên", "Tên đăng nhập", "Nhập đúng tên tài khoản bạn muốn mời.", "Gửi lời mời"],
  remove_member: ["Xóa thành viên", "Tên đăng nhập của thành viên", "Thành viên sẽ mất quyền xem và nhận tin mới của nhóm.", "Xóa thành viên"],
  leave_group: ["Rời nhóm", "Tên đăng nhập của người kế nhiệm", "Chủ nhóm cần chọn một thành viên đang ở trong nhóm.", "Rời nhóm"],
};

function showAction(action: GroupAction) {
  selectedAction = action;
  actionGroup = active;
  const [title, label, help, submit] = actions[action];
  const needsInput = action !== "leave_group" || active?.owner_id === account?.user_id;
  element("dialog-title").textContent = title;
  element("field-label").textContent = label;
  element("dialog-help").textContent = needsInput ? help : "Bạn có thể tham gia lại nếu được mời.";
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
  const group = actionGroup;
  const value = dialogValue.value.trim();
  const data: Record<string, string | number | boolean> = {};
  if (dialogValue.required && !value) throw new Error("Hãy điền thông tin trước khi xác nhận.");
  if (action === "create_group") data.name = value;
  else {
    data.group_id = group!.group_id;
    if (action === "invite_member") data.invitee_username = value;
    if (action !== "invite_member" && dialogValue.required) {
      const member = await request<Account>("find_user", { username: value });
      data[action === "remove_member" ? "member_id" : "successor_id"] = member.user_id;
    }
  }
  const result = await request<{ group_id?: number }>(action, data);
  dialog.close();
  if (action === "leave_group" && group) savedMessages.delete(group.group_id);
  feedback(notice, action === "invite_member" ? "Đã gửi lời mời cho " + data.invitee_username + "." : "Đã cập nhật nhóm.");
  try {
    await refreshLists();
    const opened = result.group_id;
    if (opened) selectGroup(groups.find((item) => item.group_id === opened));
  } catch (error) { feedback(notice, errorText(error)); }
}

for (const [id, action] of Object.entries({
  "new-group": "create_group",
  invite: "invite_member", remove: "remove_member", leave: "leave_group",
} as const)) element(id).onclick = () => showAction(action);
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
