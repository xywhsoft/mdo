import { validateCatalogLanguages, validateCatalogText, localizedCatalogEntity, canonicalCatalogText } from "./catalog-localization.js";
// Small data-only catalog. API product variants have independent addresses;
// an ordinary API key must never silently use a Coding Plan endpoint.
const chat = "openai-chat-completions", messages = "anthropic-messages";
const variant = (id, label, base, models, protocol = chat) => ({ id, label, base, models, protocol });
// A server catalog may select a known profile but never supply arbitrary
// request headers, secret references, or redirect targets.
const openCodeBase = id => "https://opencode.ai/inference" + (id === "go" ? "/go" : "");
const openCode = { id: "opencode", name: "OpenCode", keyUrl: "https://opencode.ai/console",
  variants: ["go", "api"].map(id => ({
    ...variant(id, id === "go" ? "OpenCode Go" : "openCodePayAsYouGo", openCodeBase(id) + "/openai/v1", []),
    kind: id === "go" ? "subscription" : "api", request_profile: "opencode-" + id,
    source_url: "https://opencode.ai/docs/console/" + (id === "go" ? "go" : "api/inference"),
  })) };
function trustedOpenCode(product) {
  return ["go", "api"].includes(product.id) && product.request_profile === "opencode-" + product.id &&
    product.protocol === chat && product.base === openCodeBase(product.id) + "/openai/v1";
}
// Keep setup available with older catalogs or while the catalog is offline.
export let providerPresets = [openCode, { id: "custom", name: "Custom supplier", labelKey: "customSupplier", custom: true,
  variants: [variant("chat", "chatCompletions", "", []), variant("responses", "responses", "", [], "openai-responses"),
    variant("messages", "anthropicMessages", "", [], messages)] }];
export function setProviderCatalog(items, metadata = {}) {
  const languages = validateCatalogLanguages(metadata);
  const valid = items.filter(item => item && /^[A-Za-z0-9._-]{1,90}$/.test(item.id) && item.id !== "custom" &&
    typeof item.name === "string" && item.name.length <= 128 && Array.isArray(item.variants) && item.variants.length && item.variants.length <= 16 &&
    item.variants.every(v => typeof v.id === "string" && typeof v.base === "string" &&
      [chat, "openai-responses", messages].includes(v.protocol) && Array.isArray(v.models) && v.models.every(id => typeof id === "string" && id.length <= 256)));
  if (valid.length !== items.length) throw new Error("Invalid supplier catalog");
  for (const provider of valid) {
    validateCatalogText(provider, ["name", "description"], languages);
    for (const variant of provider.variants) validateCatalogText(variant, ["label", "description", "key_note"], languages);
  }
  const products = valid.filter(p => p.id !== "opencode" ||
    (p.variants.every(trustedOpenCode) && p.variants.some(v => v.id === "go")));
  if (!products.some(p => p.id === "opencode")) products.push(openCode);
  providerPresets = [...products.map(provider => {
    if (provider === openCode) return openCode;
    const value = localizedCatalogEntity(provider, ["name", "description"], languages);
    if (provider.id === "opencode") value.keyUrl = openCode.keyUrl;
    value.variants = provider.variants.map(variant => localizedCatalogEntity(variant, ["label", "description", "key_note"], languages));
    return value;
  }), providerPresets.find(item => item.id === "custom")];
}

export function presetVariant(id, variantId) {
  const preset = providerPresets.find((item) => item.id === id);
  return preset?.variants.find((item) => item.id === variantId) || preset?.variants[0];
}

export function uniqueId(hint, entries) {
  const base = hint.replace(/[^a-zA-Z0-9._-]+/g, "-").replace(/^-+|-+$/g, "").slice(0, 90) || "custom";
  let id = base, index = 2;
  while (entries.some((item) => item.id === id)) id = `${base}-${index++}`;
  return id;
}

export function presetProvider(preset, selected, entries = [], base = selected.base) {
  base = base.trim().replace(/\/+$/, "");
  const endpoints = selected.protocol === messages ? { anthropic_messages: `${base}/messages` }
    : selected.protocol === "openai-responses" ? { responses: `${base}/responses`, ...(!preset.custom ? { chat_completions: `${base}/chat/completions` } : {}) }
      : { chat_completions: `${base}/chat/completions` };
  const profile = {};
  if (preset.id === "opencode" && trustedOpenCode(selected) && base === selected.base) {
    const root = openCodeBase(selected.id);
    endpoints.responses = root + "/openai/v1/responses";
    endpoints.anthropic_messages = root + "/anthropic/v1/messages";
    Object.assign(profile, { models_url: root + "/v1/models", auth_mode: "bearer",
      headers: [{ name: "x-opencode-session", value: "ses_${session.id}", scope: "inference" }] });
  }
  return { ...profile, id: uniqueId(preset.id, entries), name: preset.id === "opencode"
    ? (selected.id === "go" ? "OpenCode Go" : "OpenCode API") : canonicalCatalogText(preset, "name"), builtin: false,
    editable: true, removable: true, verify_peer: true, timeout_ms: preset.id === "opencode" ? 600000 : 120000,
    template_id: preset.id, template_variant: selected.id, endpoints };
}

export function presetModel(provider, wireModel, entries = []) {
  const selected = presetVariant(provider.template_id, provider.template_variant);
  const protocol = selected?.protocol || (provider.endpoints.responses ? "openai-responses" :
    provider.endpoints.chat_completions ? chat : messages);
  // Conservative limits for unknown catalog IDs; never infer vision or tool
  // parallelism from a model name. Advanced edits survive future discovery.
  const local = providerPresets.find((item) => item.id === provider.template_id)?.local;
  const context = local ? 8192 : 65536, output = local ? 2048 : 8192;
  const reasoning = ["default"];
  const capabilities = ["text-input", "tool-result-input", "text-output", "tool-call-output", "streaming"];

  return { id: uniqueId(`${provider.id}-${wireModel}`, entries), name: wireModel,
    provider: provider.id, wire_model: wireModel, builtin: false, free: false,
    editable: true, removable: true, protocols: [protocol], default_protocol: protocol,
    capabilities, reasoning_efforts: reasoning, default_reasoning_effort: "default", attachments: [],
    window: { mode: "shared-context", context_tokens: context, max_input_tokens: context - output,
      max_output_tokens: output, output_reserve_tokens: output / 2, summary_tokens: Math.min(2048, output / 4) } };
}

export function suggestedModels(ids, recommendations = []) {
  const available = new Set(ids);
  const preferred = recommendations.filter((id) => available.has(id));
  const others = ids.filter((id) => !/(embed|whisper|tts|audio|image|rerank|moderation|dall-e|sora)/i.test(id));
  return [...new Set([...preferred, ...others])].slice(0, 2);
}

// Rendering never edits the saved name. A custom name always wins.
export function providerDisplayName(provider) {
  const preset = providerPresets.find(value => value.id === provider.template_id);
  return preset && provider.name === canonicalCatalogText(preset, "name") ? preset.name : provider.name;
}
