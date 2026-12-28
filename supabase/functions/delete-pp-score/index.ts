// GD-PP Moderator Edge Function: delete-pp-score
// Deploy with: npx supabase functions deploy delete-pp-score --no-verify-jwt
// Strictly verifies the caller's Argon v2 token server-side against https://argon.globed.dev/v2/token/validate,
// enforces moderator role (public.moderators / bootstrap exact match for 'ulyxx3'),
// deletes either a single (target_account_id, level_id) score OR all scores for target_account_id,
// and immediately recalculates global rankings.

import { createClient } from "https://esm.sh/@supabase/supabase-js@2";

const CORS_HEADERS: Record<string, string> = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Headers": "authorization, x-client-info, apikey, content-type",
  "Access-Control-Allow-Methods": "POST, OPTIONS",
};

const ARGON_VALIDATE_URL = "https://argon.globed.dev/v2/token/validate";
const BOOTSTRAP_MOD_USERNAME = "ulyxx3";

function jsonResponse(body: Record<string, unknown>, status = 200): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { ...CORS_HEADERS, "Content-Type": "application/json" },
  });
}

interface DeleteScoreBody {
  argon_token?: string;
  target_account_id?: number;
  level_id?: number;
  delete_all?: boolean;
}

interface ArgonValidateResponse {
  valid?: boolean;
  account_data?: {
    account_id?: number;
    username?: string;
  };
  account_id?: number;
  username?: string;
}

Deno.serve(async (req: Request) => {
  if (req.method === "OPTIONS") {
    return new Response("ok", { headers: CORS_HEADERS });
  }
  if (req.method !== "POST") {
    return jsonResponse({ ok: false, error: "Method not allowed" }, 405);
  }

  let body: DeleteScoreBody;
  try {
    body = await req.json();
  } catch {
    return jsonResponse({ ok: false, error: "Invalid JSON body" }, 400);
  }

  const { argon_token, target_account_id, level_id = 0, delete_all = false } = body;

  if (typeof argon_token !== "string" || argon_token.trim().length < 8) {
    return jsonResponse({ ok: false, error: "Missing or invalid argon_token" }, 400);
  }
  if (typeof target_account_id !== "number" || !Number.isInteger(target_account_id) || target_account_id <= 0) {
    return jsonResponse({ ok: false, error: "Invalid target_account_id" }, 400);
  }
  if (!delete_all && (typeof level_id !== "number" || !Number.isInteger(level_id) || level_id <= 0)) {
    return jsonResponse({ ok: false, error: "Missing valid level_id (or set delete_all: true)" }, 400);
  }

  // 1. Validate caller's Argon v2 token server-side
  let argonData: ArgonValidateResponse;
  try {
    const argonRes = await fetch(ARGON_VALIDATE_URL, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ token: argon_token }),
    });
    if (!argonRes.ok) {
      return jsonResponse({ ok: false, error: `Argon validation failed (HTTP ${argonRes.status})` }, 401);
    }
    argonData = await argonRes.json();
  } catch {
    return jsonResponse({ ok: false, error: "Failed to contact Argon validation server" }, 502);
  }

  const callerAccountId = argonData.account_data?.account_id ?? argonData.account_id;
  const callerUsername = argonData.account_data?.username ?? argonData.username;
  if (!argonData.valid || !callerAccountId || !callerUsername) {
    return jsonResponse({ ok: false, error: "Invalid or expired Argon token" }, 401);
  }

  const supabaseUrl = Deno.env.get("SUPABASE_URL");
  const serviceRoleKey = Deno.env.get("SUPABASE_SERVICE_ROLE_KEY");
  if (!supabaseUrl || !serviceRoleKey) {
    return jsonResponse({ ok: false, error: "Server Supabase credentials not configured" }, 500);
  }

  const supabase = createClient(supabaseUrl, serviceRoleKey, {
    auth: { persistSession: false, autoRefreshToken: false },
  });

  // 2. Verify moderator role strictly server-side
  const { data: modRow, error: modErr } = await supabase
    .from("moderators")
    .select("account_id, username")
    .eq("account_id", callerAccountId)
    .maybeSingle();

  if (modErr) {
    return jsonResponse({ ok: false, error: modErr.message }, 500);
  }

  let isAuthorized = Boolean(modRow);
  if (!isAuthorized && callerUsername.toLowerCase() === BOOTSTRAP_MOD_USERNAME) {
    // Ground-truth Argon-verified bootstrap for Ulyxx3
    await supabase.from("moderators").upsert(
      { account_id: callerAccountId, username: callerUsername },
      { onConflict: "account_id" },
    );
    isAuthorized = true;
  }

  if (!isAuthorized) {
    return jsonResponse({ ok: false, error: "Forbidden: moderator role required" }, 403);
  }

  // 3. Delete either the entire player profile/scores OR a single (target_account_id, level_id) score
  if (delete_all) {
    const { error: bestDelErr } = await supabase
      .from("player_best_scores")
      .delete()
      .eq("account_id", target_account_id);
    if (bestDelErr) return jsonResponse({ ok: false, error: bestDelErr.message }, 500);

    await supabase
      .from("player_score_history")
      .delete()
      .eq("account_id", target_account_id);

    const { error: profDelErr } = await supabase
      .from("player_profiles")
      .delete()
      .eq("account_id", target_account_id);
    if (profDelErr) return jsonResponse({ ok: false, error: profDelErr.message }, 500);

    return jsonResponse({
      ok: true,
      deleted_all: true,
      target_account_id,
    });
  }

  const { error: delScoreErr } = await supabase
    .from("player_best_scores")
    .delete()
    .eq("account_id", target_account_id)
    .eq("level_id", level_id);
  if (delScoreErr) {
    return jsonResponse({ ok: false, error: delScoreErr.message }, 500);
  }

  await supabase
    .from("player_score_history")
    .delete()
    .eq("account_id", target_account_id)
    .eq("level_id", level_id);

  // Check if player still has any best scores; if empty, remove profile row cleanly.
  const { count, error: countErr } = await supabase
    .from("player_best_scores")
    .select("*", { count: "exact", head: true })
    .eq("account_id", target_account_id);
  if (countErr) {
    return jsonResponse({ ok: false, error: countErr.message }, 500);
  }

  if (!count || count === 0) {
    await supabase.from("player_profiles").delete().eq("account_id", target_account_id);
    return jsonResponse({
      ok: true,
      deleted_all: false,
      target_account_id,
      level_id,
      profile_removed: true,
    });
  }

  const { data: targetProfile } = await supabase
    .from("player_profiles")
    .select("username")
    .eq("account_id", target_account_id)
    .maybeSingle();

  const { error: rpcErr } = await supabase.rpc("recalculate_player_profile", {
    p_account_id: target_account_id,
    p_username: targetProfile?.username ?? `Player ${target_account_id}`,
  });
  if (rpcErr) {
    return jsonResponse({ ok: false, error: rpcErr.message }, 500);
  }

  return jsonResponse({
    ok: true,
    deleted_all: false,
    target_account_id,
    level_id,
    profile_removed: false,
  });
});
