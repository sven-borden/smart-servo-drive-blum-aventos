// "Messages on this device": asks the browser for a push subscription and hands
// it to the server.
const panel = document.getElementById("phone")!;
const said = document.getElementById("said")!;
const key = panel.dataset["key"]!;

type State = "ios" | "none" | "denied" | "off" | "on";
function show(state: State): void {
  for (const part of panel.querySelectorAll<HTMLElement>("[data-when]")) part.hidden = part.dataset["when"] !== state;
}

const api = async (body: object): Promise<{ id?: number; sent?: boolean }> => {
  const response = await fetch("/api/push", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  if (!response.ok || response.redirected) throw new Error(`the site answered ${response.status}`);
  return response.json();
};

const worker = async () => (await navigator.serviceWorker.register("/sw.js"), navigator.serviceWorker.ready);
const current = async () => (await worker()).pushManager.getSubscription();

/** On only if the server knows this browser too: it may have been removed from another one. */
async function look(): Promise<void> {
  if (!("serviceWorker" in navigator && "PushManager" in window && "Notification" in window)) {
    const apple = /iPhone|iPad/.test(navigator.userAgent) || (navigator.userAgent.includes("Macintosh") && navigator.maxTouchPoints > 1);
    return show(apple ? "ios" : "none");
  }
  if (Notification.permission === "denied") return show("denied");
  const subscription = await current();
  const { id } = subscription ? await api({ act: "find", endpoint: subscription.endpoint }) : {};
  if (id) panel.querySelector(`[data-phone="${id}"] .muted`)?.append(", this one");
  show(id ? "on" : "off");
}

const actions: Record<string, () => Promise<string>> = {
  async on() {
    // First of all, in the tap itself: Safari asks only then.
    if ((await Notification.requestPermission()) !== "granted") {
      await look();
      return Notification.permission === "denied" ? "" : "Not turned on.";
    }
    const { pushManager } = await worker();
    await (await pushManager.getSubscription())?.unsubscribe();   // it may belong to another key
    const subscription = await pushManager.subscribe({ userVisibleOnly: true, applicationServerKey: key });
    await api({ act: "on", subscription });
    show("on");
    return "Turned on. Send a test to see one.";
  },
  async off() {
    const subscription = await current();
    if (subscription) {
      await api({ act: "off", endpoint: subscription.endpoint });
      await subscription.unsubscribe();
    }
    show("off");
    return "Turned off on this device.";
  },
  async test() {
    const subscription = await current();
    const { sent } = subscription ? await api({ act: "test", endpoint: subscription.endpoint }) : {};
    if (!sent) await look();
    return sent ? "Sent. It shows in a few seconds." : "The test could not be sent.";
  },
};

panel.addEventListener("click", async (event) => {
  const button = (event.target as Element).closest<HTMLButtonElement>("button[data-do]");
  if (!button) return;
  button.disabled = true;
  said.textContent = "";
  said.textContent = await actions[button.dataset["do"]!]!().catch((error: Error) => `That did not work: ${error.message}.`);
  button.disabled = false;
});
look().catch(() => show("none"));
