// GD-PP Phase 5 Edge Function: submit-pp-score
// Deploy with: supabase functions deploy submit-pp-score --no-verify-jwt
// Verifies short-lived Argon v2 tokens server-side against https://argon.globed.dev/v2/token/validate,
// enforces anti-tamper bounds against level_profiles, upserts best score per (account_id, level_id),
// and recomputes osu!-style weighted Total PP (sum(p_k * 0.95^k)).

import { createClient } from "https://esm.sh/@supabase/supabase-js@2";

const CORS_HEADERS: Record<string, string> = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Headers": "authorization, x-client-info, apikey, content-type",
  "Access-Control-Allow-Methods": "POST, OPTIONS",
};

const ARGON_VALIDATE_URL = "https://argon.globed.dev/v2/token/validate";
const MAX_CALIBRATED_PP = 1300;

function jsonResponse(body: Record<string, unknown>, status = 200): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { ...CORS_HEADERS, "Content-Type": "application/json" },
  });
}

interface SubmitScoreBody {
  argon_token?: string;
  level_id?: number;
  level_version?: number;
  level_name?: string;
  earned_pp?: number;
  clean_chokes?: number;
  total_chokes?: number;
  noclip_misses?: number;
  progress_pct?: number;
  integrity_status?: string;
}

interface ArgonAccountData {
  account_id?: number;
  user_id?: number;
  username?: string;
}

interface ArgonValidateResponse {
  valid?: boolean;
  account_data?: ArgonAccountData;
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

  let body: SubmitScoreBody;
  try {
    body = await req.json();
  } catch {
    return jsonResponse({ ok: false, error: "Invalid JSON body" }, 400);
  }

  const {
    argon_token,
    level_id,
    level_version,
    level_name = "",
    earned_pp,
    clean_chokes = 0,
    total_chokes = 0,
    noclip_misses = 0,
    progress_pct = 0,
    integrity_status,
  } = body;

  if (integrity_status !== "RankedEligible") {
    return jsonResponse({ ok: false, error: "Run is not RankedEligible" }, 403);
  }

  if (typeof argon_token !== "string" || argon_token.trim().length < 8) {
    return jsonResponse({ ok: false, error: "Missing or invalid argon_token" }, 400);
  }

  if (
    typeof level_id !== "number" || !Number.isInteger(level_id) || level_id <= 0 ||
    typeof level_version !== "number" || !Number.isInteger(level_version) || level_version < 0 ||
    typeof earned_pp !== "number" || !Number.isFinite(earned_pp) || earned_pp < 0 ||
    typeof progress_pct !== "number" || !Number.isFinite(progress_pct) || progress_pct < 0 || progress_pct > 100 ||
    typeof clean_chokes !== "number" || !Number.isInteger(clean_chokes) || clean_chokes < 0 ||
    typeof total_chokes !== "number" || !Number.isInteger(total_chokes) || total_chokes < clean_chokes ||
    typeof noclip_misses !== "number" || !Number.isFinite(noclip_misses) || noclip_misses < 0
  ) {
    return jsonResponse({ ok: false, error: "Invalid score payload fields or bounds" }, 400);
  }

  // 1. Validate Argon v2 token server-side — never trust client-supplied account_id or username.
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

  const verifiedAccountId = argonData.account_data?.account_id ?? argonData.account_id;
  const verifiedUsername = argonData.account_data?.username ?? argonData.username;
  if (!argonData.valid || !verifiedAccountId || !verifiedUsername) {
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

  // 2. Verify level profile exists, is Rated (stars > 0), and check calibrated PP anti-tamper bounds.
  const { data: levelProfile, error: levelErr } = await supabase
    .from("level_profiles")
    .select("level_id, level_version, level_name, schema_version, stars_count, is_rated, star_rating, max_pp")
    .eq("level_id", level_id)
    .eq("level_version", level_version)
    .maybeSingle();

  if (levelErr) {
    return jsonResponse({ ok: false, error: levelErr.message }, 500);
  }
  if (!levelProfile) {
    return jsonResponse({ ok: false, error: "Level profile not found; scan/upload level first" }, 404);
  }
  if (!levelProfile.is_rated || Number(levelProfile.stars_count ?? 0) <= 0) {
    return jsonResponse(
      { ok: false, error: "Ranked PP is only awarded on Rated levels (stars > 0)" },
      403,
    );
  }
  if (earned_pp > MAX_CALIBRATED_PP) {
    return jsonResponse(
      { ok: false, error: `earned_pp (${earned_pp}) exceeds calibrated max PP ceiling (${MAX_CALIBRATED_PP})` },
      400,
    );
  }

  if (earned_pp > Number(levelProfile.max_pp) + 0.5) {
    return jsonResponse(
      { ok: false, error: `earned_pp (${earned_pp}) exceeds level max_pp (${levelProfile.max_pp})` },
      400,
    );
  }

  const sanitizedLevelName = (typeof level_name === "string" && level_name.length > 0)
    ? level_name.slice(0, 64)
    : (levelProfile.level_name || `Level ${level_id}`);

  // 3. Record audit entry in player_score_history
  const { error: historyErr } = await supabase.from("player_score_history").insert({
    account_id: verifiedAccountId,
    username: verifiedUsername,
    level_id,
    level_version,
    level_name: sanitizedLevelName,
    earned_pp,
    max_pp: levelProfile.max_pp,
    clean_chokes,
    total_chokes,
    noclip_misses,
    progress_pct,
  });
  if (historyErr) {
    return jsonResponse({ ok: false, error: historyErr.message }, 500);
  }

  // 4. Snapshot previous profile total PP and existing PB for (account_id, level_id)
  const { data: prevProfile } = await supabase
    .from("player_profiles")
    .select("total_pp")
    .eq("account_id", verifiedAccountId)
    .maybeSingle();
  const prevTotalPP = Number(prevProfile?.total_pp ?? 0);

  const { data: existingBest, error: bestFetchErr } = await supabase
    .from("player_best_scores")
    .select("earned_pp")
    .eq("account_id", verifiedAccountId)
    .eq("level_id", level_id)
    .maybeSingle();
  if (bestFetchErr) {
    return jsonResponse({ ok: false, error: bestFetchErr.message }, 500);
  }

  const previousBestPP = Number(existingBest?.earned_pp ?? 0);
  const isNewPB = !existingBest || earned_pp > previousBestPP;

  if (isNewPB) {
    const { error: upsertErr } = await supabase.from("player_best_scores").upsert(
      {
        account_id: verifiedAccountId,
        level_id,
        level_version,
        level_name: sanitizedLevelName,
        star_rating: levelProfile.star_rating,
        earned_pp,
        max_pp: levelProfile.max_pp,
        clean_chokes,
        total_chokes,
        noclip_misses,
        progress_pct,
        achieved_at: new Date().toISOString(),
      },
      { onConflict: "account_id,level_id" },
    );
    if (upsertErr) {
      return jsonResponse({ ok: false, error: upsertErr.message }, 500);
    }
  }

  // 5. Recompute osu!-style weighted Total PP & global rank server-side
  const { data: rpcRows, error: rpcErr } = await supabase.rpc("recalculate_player_profile", {
    p_account_id: verifiedAccountId,
    p_username: verifiedUsername,
  });
  if (rpcErr) {
    return jsonResponse({ ok: false, error: rpcErr.message }, 500);
  }

  const row = Array.isArray(rpcRows) ? rpcRows[0] : rpcRows;
  const newTotalPP = Number(row?.total_pp ?? prevTotalPP);
  const globalRank = Number(row?.global_rank ?? 0);

  return jsonResponse({
    ok: true,
    is_new_pb: isNewPB,
    account_id: verifiedAccountId,
    username: verifiedUsername,
    earned_pp,
    previous_best_pp: previousBestPP,
    total_pp: newTotalPP,
    pp_gain: Math.max(0, newTotalPP - prevTotalPP),
    global_rank: globalRank,
  });
});
