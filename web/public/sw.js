// Shows the messages that the site sends to this device, and opens the site
// when one is tapped. It keeps no pages: without the site there is nothing to see.
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (event) => event.waitUntil(self.clients.claim()));

self.addEventListener("push", (event) => {
  let note = { title: "Flaps", body: "Something needs a look." };
  try {
    note = event.data.json();
  } catch {
    // A message must be shown in any case, or the browser ends the subscription.
  }
  // A message with the tag of one that is still shown takes its place. Without
  // "renotify" that happens without a sound, and the second time a flap did not
  // close would go unnoticed. Where a browser does not know the word, the time in
  // the text still tells the two apart.
  event.waitUntil(
    self.registration.showNotification(note.title, { body: note.body, tag: note.tag, renotify: Boolean(note.tag), timestamp: Date.now(), icon: "/icon-192.png", badge: "/badge-96.png" }),
  );
});

// Browsers renew a subscription now and then; the site needs the new one.
self.addEventListener("pushsubscriptionchange", (event) => {
  const post = (body) => fetch("/api/push", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  event.waitUntil(
    (async () => {
      const subscription = event.newSubscription ?? (await self.registration.pushManager.subscribe(event.oldSubscription.options));
      await post({ act: "on", subscription });
      if (event.oldSubscription) await post({ act: "off", endpoint: event.oldSubscription.endpoint });
    })(),
  );
});

self.addEventListener("notificationclick", (event) => {
  event.notification.close();
  event.waitUntil(
    (async () => {
      const [open] = await self.clients.matchAll({ type: "window", includeUncontrolled: true });
      if (!open) return self.clients.openWindow("/");
      await open.focus();
      return new URL(open.url).pathname === "/" ? open : open.navigate("/").catch(() => open);
    })(),
  );
});
