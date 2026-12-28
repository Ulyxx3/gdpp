# GD-PP Supabase Backend Setup

This backend stores cached level difficulty profiles, player PP profiles, best per-level scores, and a global leaderboard using **Argon v2** account verification.

## 1. Push the database schema & RLS policies
```bash
supabase db push
```
This applies `supabase/migrations/001_init.sql`, creating:
- `level_profiles` (public read, guarded unverified writes)
- `player_profiles`, `player_best_scores`, `player_score_history` (strictly read-only for clients)
- `global_leaderboard` view (SQL `RANK()` ordering)
- `recalculate_player_profile(account_id, username)` RPC (`service_role` only, osu!-style `sum(p_k * 0.95^k)`)

## 2. Deploy the Argon v2 score submission Edge Function
```bash
supabase functions deploy submit-pp-score --no-verify-jwt
```
`--no-verify-jwt` is required because authentication uses short-lived **Argon v2** Geometry Dash tokens validated server-side against `https://argon.globed.dev/v2/token/validate`.

Supabase automatically provides `SUPABASE_URL` and `SUPABASE_SERVICE_ROLE_KEY` inside Edge Functions. **Never** embed a `service_role` key in the C++ client mod.

## 3. Configure the GD-PP mod in-game
Open **Geode → GD-PP → Settings** and set:
- **Supabase URL**: `https://<your-project-ref>.supabase.co`
- **Supabase Anon Key**: your project's public `anon` key

If either setting is left blank, GD-PP gracefully runs in offline mode (local scan, curve rendering, and Safe-Noclip PP gameplay still work fully).
