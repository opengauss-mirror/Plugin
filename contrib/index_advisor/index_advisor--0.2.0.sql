create or replace function index_advisor(
    query text
)
    returns table  (
        startup_cost_before jsonb,
        startup_cost_after jsonb,
        total_cost_before jsonb,
        total_cost_after jsonb,
        index_statements text[],
        errors text[]
    )
    volatile
    language plpgsql
    as $$
declare
    n_args int;
    prepared_statement_name text = 'index_advisor_' || pg_backend_pid() || '_' || substr(md5(random()::text), 1, 16);
    prepared_created boolean = false;
    saved_plan_cache_mode text = current_setting('plan_cache_mode');
    original_indexes oid[];
    cleanup_id oid;
    hypopg_schema_name text = (select n.nspname from pg_catalog.pg_extension e join pg_catalog.pg_namespace n on n.oid=e.extnamespace where e.extname = 'hypopg');
    explain_plan_statement text;
    error_message text;
    rec record;
    plan_initial jsonb;
    plan_final jsonb;
    statements text[] = '{}';
begin

    -- Preserve caller-owned hypothetical indexes and prepared statements.
    execute format('select coalesce(array_agg(indexrelid), array[]::oid[]) from %I.hypopg()', hypopg_schema_name)
        into original_indexes;
    begin
        -- Use the database parser: semicolons in comments/strings are legal.
        execute format('select %I.hypopg_check_query($1)', hypopg_schema_name)
            into query using query;

        -- Hack to support PostgREST because the prepared statement for args incorrectly defaults to text
        query := replace(query, 'WITH pgrst_payload AS (SELECT $1 AS json_data)', 'WITH pgrst_payload AS (SELECT $1::json AS json_data)');

        -- Create a prepared statement for the given query

        execute format('prepare %I as %s', prepared_statement_name, query);
        prepared_created := true;

        -- Detect how many arguments are present in the prepared statement
        n_args = (
            select
                coalesce(array_length(parameter_types, 1), 0)
            from
                pg_prepared_statements
            where
                name = prepared_statement_name
            limit
                1
        );

        -- Create a SQL statement that can be executed to collect the explain plan
        explain_plan_statement = format(
            'explain (format json) execute %I%s',
            --'explain (format json) execute %I%s',
            prepared_statement_name,
            case
                when n_args = 0 then ''
                else format(
                    '(%s)', array_to_string(array_fill('null'::text, array[n_args]), ',')
                )
            end
        );

        perform set_config('plan_cache_mode', 'force_generic_plan', true);

        -- Store the query plan before any new indexes
        execute explain_plan_statement into plan_initial;

        -- Create possible indexes
        for rec in (
            with extension_regclass as (
                select
                    distinct objid as oid
                from
                    pg_catalog.pg_depend
                where
                    deptype = 'e'
            )
            select
                pn.nspname as schema_name,
                pc.relname as table_name,
                pa.attname as column_name,
                format(
                    'select %I.hypopg_create_index(%L)',
                    hypopg_schema_name,
                    format('create index on %I.%I(%I)', pn.nspname, pc.relname, pa.attname)
                ) hypopg_statement
            from
                pg_catalog.pg_class pc
                join pg_catalog.pg_namespace pn on pn.oid = pc.relnamespace
                join pg_catalog.pg_attribute pa
                    on pc.oid = pa.attrelid
                left join extension_regclass er
                    on pc.oid = er.oid
                left join pg_catalog.pg_index pi
                    on pc.oid = pi.indrelid
                    and (select array_agg(x) from unnest(pi.indkey) v(x)) = array[pa.attnum]
                    and pi.indexprs is null -- ignore expression indexes
                    and pi.indpred is null -- ignore partial indexes
            where
                pn.nspname not in ( -- ignore schema list
                    'pg_catalog', 'pg_toast', 'information_schema'
                )
                and er.oid is null -- ignore entities owned by extensions
                and pc.parttype = 'n'
                and (pc.relbucket is null or pc.relbucket < 0)
                and coalesce(array_to_string(pc.reloptions, ','), '') !~* '(storage_type=ustore|orientation=column|orientation=timeseries)'
                and has_table_privilege(pc.oid, 'SELECT')
                and pn.nspname not like 'pg_%'
                and pc.relkind in ('r') -- ordinary Astore tables
                and pc.relpersistence = 'p' -- permanent tables (not unlogged or temporary)
                and pa.attnum > 0
                and not pa.attisdropped
                and pi.indrelid is null
                and pa.atttypid in (20,16,1082,1184,1114,701,23,21,700,1083,2950,1700,25,18,1042,1043)
            )
            loop
                -- Create the hypothetical index
                execute rec.hypopg_statement;
            end loop;

        /*
        for rec in select * from hypopg()
            loop
                raise notice '%', rec;
            end loop;
        */

        -- Create a prepared statement for the given query
        -- The original prepared statement MUST be dropped because its plan is cached
        execute format('deallocate %I', prepared_statement_name);
        prepared_created := false;
        execute format('prepare %I as %s', prepared_statement_name, query);
        prepared_created := true;

        -- Store the query plan after new indexes
        execute explain_plan_statement into plan_final;

        --raise notice '%', plan_final;

        -- Idenfity referenced indexes in new plan
        execute format(
            'select
                coalesce(array_agg(%I.hypopg_get_indexdef(indexrelid) order by indrelid, indkey::text), $i${}$i$::text[])
            from
                %I.hypopg()
            where
                position(indexname in %L) > 0 and not (indexrelid = any(%L::oid[]))
            ',
            hypopg_schema_name,
            hypopg_schema_name,
            plan_final::text,
            original_indexes::text
        ) into statements;

        -- Remove only hypothetical indexes created by this invocation
        for cleanup_id in execute format('select indexrelid from %I.hypopg() where not(indexrelid = any($1))', hypopg_schema_name) using original_indexes
        loop
            execute format('select %I.hypopg_drop_index($1)', hypopg_schema_name) using cleanup_id;
        end loop;

        -- Release only this invocation's prepared statement and GUC change.
        execute format('deallocate %I', prepared_statement_name);
        prepared_created := false;
        perform set_config('plan_cache_mode', saved_plan_cache_mode, true);


        return query values (
            (plan_initial -> 0 -> 'Plan' -> 'Startup Cost'),
            (plan_final -> 0 -> 'Plan' -> 'Startup Cost'),
            (plan_initial -> 0 -> 'Plan' -> 'Total Cost'),
            (plan_final -> 0 -> 'Plan' -> 'Total Cost'),
            statements::text[],
            array[]::text[]
        );
        return;

    exception when others then
        get stacked diagnostics error_message = MESSAGE_TEXT;
        -- HypoPG state and PREPARE survive transaction rollback: clean them here.
        for cleanup_id in execute format('select indexrelid from %I.hypopg() where not(indexrelid = any($1))', hypopg_schema_name) using original_indexes
        loop
            execute format('select %I.hypopg_drop_index($1)', hypopg_schema_name) using cleanup_id;
        end loop;
        if prepared_created then
            execute format('deallocate %I', prepared_statement_name);
        end if;
        perform set_config('plan_cache_mode', saved_plan_cache_mode, true);

        return query values (
            null::jsonb,
            null::jsonb,
            null::jsonb,
            null::jsonb,
            array[]::text[],
            array[error_message]::text[]
        );
        return;
    end;

end;
$$;
