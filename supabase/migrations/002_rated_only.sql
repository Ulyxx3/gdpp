-- GD-PP Schema Update: Rated-Only PP & Calibrated Schema v2
-- Run via: npx supabase db push --remote

ALTER TABLE public.level_profiles
    ADD COLUMN IF NOT EXISTS stars_count INT NOT NULL DEFAULT 0 CHECK (stars_count >= 0),
    ADD COLUMN IF NOT EXISTS is_rated    BOOLEAN NOT NULL DEFAULT FALSE;

-- Keep is_rated strictly derived from stars_count > 0 so clients cannot spoof is_rated = true
-- while reporting stars_count = 0.
CREATE OR REPLACE FUNCTION public.guard_level_profiles()
RETURNS TRIGGER
LANGUAGE plpgsql
AS $$
BEGIN
    NEW.stars_count := GREATEST(0, COALESCE(NEW.stars_count, 0));
    NEW.is_rated := (NEW.stars_count > 0);

    IF TG_OP = 'INSERT' THEN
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
