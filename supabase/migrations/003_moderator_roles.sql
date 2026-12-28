-- GD-PP Moderator Roles (Ulyxx3)
-- Run via: npx supabase db push --remote

CREATE TABLE IF NOT EXISTS public.moderators (
    account_id INT PRIMARY KEY CHECK (account_id > 0),
    username   TEXT NOT NULL,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

ALTER TABLE public.moderators ENABLE ROW LEVEL SECURITY;

-- Public read so the client knows whether to show mod delete controls;
-- zero client INSERT/UPDATE/DELETE policies (service_role only).
DROP POLICY IF EXISTS "moderators_public_read" ON public.moderators;
CREATE POLICY "moderators_public_read"
    ON public.moderators FOR SELECT
    USING (true);

GRANT SELECT ON public.moderators TO anon, authenticated;

-- Automatically seed Ulyxx3 if already present in player_profiles.
INSERT INTO public.moderators (account_id, username)
SELECT account_id, username
FROM public.player_profiles
WHERE LOWER(username) = 'ulyxx3'
ON CONFLICT (account_id) DO NOTHING;

-- If Ulyxx3 has not submitted a score yet, manually insert your GD account_id:
-- INSERT INTO public.moderators (account_id, username) VALUES (<YOUR_GD_ACCOUNT_ID>, 'Ulyxx3')
-- ON CONFLICT (account_id) DO UPDATE SET username = EXCLUDED.username;
