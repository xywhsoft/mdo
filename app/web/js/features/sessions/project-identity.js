function pathName(path) {
  return path.trim().replace(/[\\/]+$/, "").split(/[\\/]/).at(-1) || "";
}

export function projectIdFromName(name) {
  const slug = name.toLowerCase().replace(/[^a-z0-9._-]+/g, "-")
    .replace(/^[._-]+|[._-]+$/g, "").slice(0, 64);
  if (slug) return slug;
  // Names without ASCII slug characters (for example Chinese workspace
  // folders) still need a stable suggestion: derive it from the name itself
  // instead of the clock, so it does not change on every keystroke.
  let hash = 0x811c9dc5;
  for (const char of name.trim()) {
    hash ^= char.codePointAt(0);
    hash = Math.imul(hash, 0x01000193) >>> 0;
  }
  return `project-${hash.toString(36)}`;
}

export function projectDefaultsFromWorkspace(workspaceRoot) {
  const workspace_root = workspaceRoot.trim();
  const name = pathName(workspace_root);
  return { workspace_root, name, id: projectIdFromName(name) };
}
