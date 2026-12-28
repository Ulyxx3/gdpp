-- GD-PP Phase 5 Initial Schema, RLS Policies, Leaderboard View & Weighted Total PP RPC
-- Run via: supabase db push

-- 1. Cached Level Difficulty Profiles
CREATE TABLE IF NOT EXISTS public.level_profiles (
    level_id            INT NOT NULL CHECK (level_id > 0),
    level_version       INT NOT NULL DEFAULT 1 CHECK (level_version >= 0),
    level_name          TEXT NOT NULL DEFAULT '',
    schema_version      INT NOT NULL DEFAULT 1 CHECK (schema_version >= 1),
    star_rating         REAL NOT NULL CHECK (star_rating >= 0 AND star_rating <= 25),
    max_pp              REAL NOT NULL CHECK (max_pp >= 0 AND max_pp <= 5000),
    peak_strain         REAL NOT NULL DEFAULT 0 CHECK (peak_strain >= 0),
    peak_cps            REAL NOT NULL DEFAULT 0 CHECK (peak_cps >= 0 AND peak_cps <= 100),
    min_window_ticks    INT NOT NULL DEFAULT 0 CHECK (min_window_ticks >= 0),
    action_count        INT NOT NULL DEFAULT 0 CHECK (action_count >= 0),
    level_length_x      REAL NOT NULL DEFAULT 0 CHECK (level_length_x >= 0),
    curve_json          JSONB NOT NULL CHECK (
        jsonb_typeof(curve_json) = 'array'
        AND jsonb_array_length(curve_json) BETWEEN 10 AND 200
    ),
    choke_points_json   JSONB NOT NULL DEFAULT '[]'::jsonb CHECK (
        jsonb_typeof(choke_points_json) = 'array'
    ),
    used_macro_fallback BOOLEAN NOT NULL DEFAULT FALSE,
    inhuman_flag        BOOLEAN NOT NULL DEFAULT FALSE,
    solver_confidence   TEXT NOT NULL DEFAULT 'none',
    is_verified         BOOLEAN NOT NULL DEFAULT FALSE,
    created_at          TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    updated_at          TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY (level_id, level_version)
);

CREATE OR REPLACE FUNCTION public.guard_level_profiles()
RETURNS TRIGGER
LANGUAGE plpgsql
AS $$
BEGIN
    IF TG_OP = 'INSERT' THEN
        -- Clients cannot self-mark a profile as verified.
        IF current_user IN ('anon', 'authenticated') THEN
            NEW.is_verified := FALSE;
        END IF;
        NEW.created_at := NOW();
        NEW.updated_at := NOW();
        RETURN NEW;
    ELSIF TG_OP = 'UPDATE' THEN
        IF OLD.is_verified AND current_user IN ('anon', 'authenticated') THEN
            RAISE EXCEPTION 'Cannot overwrite a verified level profile';
        END IF;
        IF current_user IN ('anon', 'authenticated') THEN
            NEW.is_verified := FALSE;
        END IF;
        NEW.created_at := OLD.created_at;
        NEW.updated_at := NOW();
        RETURN NEW;
    END IF;
    RETURN NEW;
END;
$$;

DROP TRIGGER IF EXISTS trg_guard_level_profiles ON public.level_profiles;
CREATE TRIGGER trg_guard_level_profiles
    BEFORE INSERT OR UPDATE ON public.level_profiles
    FOR EACH ROW
    EXECUTE FUNCTION public.guard_level_profiles();

-- 2. Player Profiles (read-only for clients; written exclusively by service_role Edge Function)
CREATE TABLE IF NOT EXISTS public.player_profiles (
    account_id   INT PRIMARY KEY CHECK (account_id > 0),
    username     TEXT NOT NULL,
    total_pp     REAL NOT NULL DEFAULT 0 CHECK (total_pp >= 0),
    play_count   INT NOT NULL DEFAULT 0 CHECK (play_count >= 0),
    best_play_pp REAL NOT NULL DEFAULT 0 CHECK (best_play_pp >= 0),
    updated_at   TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_player_profiles_ranking
    ON public.player_profiles (total_pp DESC, best_play_pp DESC, account_id ASC);

-- 3. Player Best Score per (account_id, level_id) — prevents farming duplicate PP
CREATE TABLE IF NOT EXISTS public.player_best_scores (
    account_id    INT NOT NULL CHECK (account_id > 0),
    level_id      INT NOT NULL CHECK (level_id > 0),
    level_version INT NOT NULL DEFAULT 1 CHECK (level_version >= 0),
    level_name    TEXT NOT NULL DEFAULT '',
    star_rating   REAL NOT NULL DEFAULT 0 CHECK (star_rating >= 0 AND star_rating <= 25),
    earned_pp     REAL NOT NULL CHECK (earned_pp >= 0 AND earned_pp <= 5000),
    max_pp        REAL NOT NULL CHECK (max_pp >= 0 AND max_pp <= 5000),
    clean_chokes  INT NOT NULL DEFAULT 0 CHECK (clean_chokes >= 0),
    total_chokes  INT NOT NULL DEFAULT 0 CHECK (total_chokes >= 0),
    noclip_misses REAL NOT NULL DEFAULT 0 CHECK (noclip_misses >= 0),
    progress_pct  REAL NOT NULL DEFAULT 0 CHECK (progress_pct >= 0 AND progress_pct <= 100),
    achieved_at   TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY (account_id, level_id),
    CHECK (clean_chokes <= total_chokes)
);

CREATE INDEX IF NOT EXISTS idx_player_best_scores_level
    ON public.player_best_scores (level_id, earned_pp DESC, achieved_at ASC);

CREATE INDEX IF NOT EXISTS idx_player_best_scores_account
    ON public.player_best_scores (account_id, earned_pp DESC);

-- 4. Score Audit History (service_role only)
CREATE TABLE IF NOT EXISTS public.player_score_history (
    id            UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    account_id    INT NOT NULL,
    username      TEXT NOT NULL,
    level_id      INT NOT NULL,
    level_version INT NOT NULL,
    level_name    TEXT NOT NULL DEFAULT '',
    earned_pp     REAL NOT NULL,
    max_pp        REAL NOT NULL,
    clean_chokes  INT NOT NULL,
    total_chokes  INT NOT NULL,
    noclip_misses REAL NOT NULL,
    progress_pct  REAL NOT NULL,
    submitted_at  TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_player_score_history_account
    ON public.player_score_history (account_id, submitted_at DESC);

-- 5. Global Leaderboard View (SQL competition RANK())
CREATE OR REPLACE VIEW public.global_leaderboard AS
SELECT
    p.account_id,
    p.username,
    p.total_pp,
    p.play_count,
    p.best_play_pp,
    p.updated_at,
    RANK() OVER (ORDER BY p.total_pp DESC, p.best_play_pp DESC, p.account_id ASC)::INT AS global_rank
FROM public.player_profiles p;

-- 6. Server-side osu!-style weighted Total PP RPC: sum(p_k * 0.95^k)
CREATE OR REPLACE FUNCTION public.recalculate_player_profile(
    p_account_id INT,
    p_username   TEXT
)
RETURNS TABLE (
    total_pp     REAL,
    global_rank  INT,
    play_count   INT,
    best_play_pp REAL
)
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = public
AS $$
DECLARE
    v_total_pp   DOUBLE PRECISION := 0;
    v_play_count INT := 0;
    v_best_pp    REAL := 0;
    v_rank       INT := 0;
BEGIN
    SELECT
        COALESCE(SUM(s.earned_pp::DOUBLE PRECISION * POWER(0.95::DOUBLE PRECISION, s.rn - 1)), 0),
        COUNT(*)::INT,
        COALESCE(MAX(s.earned_pp), 0)::REAL
    INTO v_total_pp, v_play_count, v_best_pp
    FROM (
        SELECT
            earned_pp,
            ROW_NUMBER() OVER (ORDER BY earned_pp DESC, level_id ASC) AS rn
        FROM public.player_best_scores
        WHERE account_id = p_account_id
    ) s;

    INSERT INTO public.player_profiles (account_id, username, total_pp, play_count, best_play_pp, updated_at)
    VALUES (p_account_id, p_username, v_total_pp::REAL, v_play_count, v_best_pp, NOW())
    ON CONFLICT (account_id) DO UPDATE SET
        username     = EXCLUDED.username,
        total_pp     = EXCLUDED.total_pp,
        play_count   = EXCLUDED.play_count,
        best_play_pp = EXCLUDED.best_play_pp,
        updated_at   = NOW();

    SELECT gl.global_rank
    INTO v_rank
    FROM public.global_leaderboard gl
    WHERE gl.account_id = p_account_id;

    RETURN QUERY SELECT v_total_pp::REAL, COALESCE(v_rank, 0), v_play_count, v_best_pp;
END;
$$;

REVOKE ALL ON FUNCTION public.recalculate_player_profile(INT, TEXT) FROM PUBLIC, anon, authenticated;
GRANT EXECUTE ON FUNCTION public.recalculate_player_profile(INT, TEXT) TO service_role;

-- 7. Row Level Security (RLS)
ALTER TABLE public.level_profiles ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_profiles ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_best_scores ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_score_history ENABLE ROW LEVEL SECURITY;

-- Public read access
DROP POLICY IF EXISTS "level_profiles_public_read" ON public.level_profiles;
CREATE POLICY "level_profiles_public_read"
    ON public.level_profiles FOR SELECT
    USING (true);

DROP POLICY IF EXISTS "level_profiles_anon_insert" ON public.level_profiles;
CREATE POLICY "level_profiles_anon_insert"
    ON public.level_profiles FOR INSERT
    WITH CHECK (is_verified = FALSE);

DROP POLICY IF EXISTS "level_profiles_anon_update_unverified" ON public.level_profiles;
CREATE POLICY "level_profiles_anon_update_unverified"
    ON public.level_profiles FOR UPDATE
    USING (is_verified = FALSE)
    WITH CHECK (is_verified = FALSE);

DROP POLICY IF EXISTS "player_profiles_public_read" ON public.player_profiles;
CREATE POLICY "player_profiles_public_read"
    ON public.player_profiles FOR SELECT
    USING (true);

DROP POLICY IF EXISTS "player_best_scores_public_read" ON public.player_best_scores;
CREATE POLICY "player_best_scores_public_read"
    ON public.player_best_scores FOR SELECT
    USING (true);

-- Explicitly no client write policies on player_profiles, player_best_scores, player_score_history.
GRANT SELECT ON public.global_leaderboard TO anon, authenticated;
GRANT SELECT, INSERT, UPDATE ON public.level_profiles TO anon, authenticated;
GRANT SELECT ON public.player_profiles, public.player_best_scores TO anon, authenticated;
