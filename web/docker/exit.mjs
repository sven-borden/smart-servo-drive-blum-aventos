// The server runs as the container's first process, and Linux does not end that
// one on SIGTERM unless it says so itself: without this, every stop and every
// new version waits until Docker kills it.
for (const signal of ["SIGTERM", "SIGINT"]) process.on(signal, () => process.exit(0));
