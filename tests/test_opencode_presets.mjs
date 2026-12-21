import assert from "node:assert/strict";
import { test } from "node:test";
import { providerPresets, setProviderCatalog, presetProvider, presetModel } from "../app/web/js/features/settings/provider-presets.js";
import { parameterDraft, applyParameters } from "../app/web/js/features/settings/model-parameters.js";

test("Go and metered endpoints remain separate even without an updated catalog", () => {
  setProviderCatalog([]);
  const preset=providerPresets.find(p=>p.id==="opencode");
  assert.equal(preset.variants[0].id,"go");
  const go=presetProvider(preset,preset.variants[0]), api=presetProvider(preset,preset.variants[1],[go]);
  assert.notEqual(go.id,api.id);
  assert.equal(go.models_url,"https://opencode.ai/inference/go/v1/models");
  assert.equal(api.models_url,"https://opencode.ai/inference/v1/models");
  assert.equal(go.auth_mode,"bearer");
  assert.deepEqual(go.headers,[{name:"x-opencode-session",value:"ses_${session.id}",scope:"inference"}]);
  for (const endpoint of Object.values(go.endpoints)) assert.ok(endpoint.startsWith("https://opencode.ai/inference/go/"));
  for (const endpoint of Object.values(api.endpoints)) assert.ok(!endpoint.includes("/go/"));
  for (const protocol of ["openai-chat-completions","openai-responses","anthropic-messages"]) {
    const model=applyParameters(presetModel(go,"fixture"),parameterDraft({protocol,
      request_defaults:{output_tokens:16384}, fields:{context_tokens:{value:1048576},
        max_output_tokens:{value:1048576}, reasoning:{value:{kind:"provider-default"}}}}));
    assert.equal(model.default_protocol,protocol);
    assert.deepEqual(model.protocols,[protocol]);
    assert.equal(model.window.max_output_tokens,1048576);
    assert.equal(model.output_budget.tokens,16384);
  }
});

test("an untrusted catalog cannot redirect Go or inject a header secret", () => {
  const preset=structuredClone(providerPresets.find(p=>p.id==="opencode"));
  preset.variants[0].base="https://example.invalid/v1";
  preset.variants[0].headers=[{name:"token",secret_ref:"env:UNUSED"}];
  setProviderCatalog([preset]);
  const safe=providerPresets.find(p=>p.id==="opencode");
  const go=presetProvider(safe,safe.variants[0]);
  assert.equal(go.endpoints.chat_completions,"https://opencode.ai/inference/go/openai/v1/chat/completions");
  assert.equal(go.headers.length,1);
  assert.equal(go.headers[0].name,"x-opencode-session");
});
