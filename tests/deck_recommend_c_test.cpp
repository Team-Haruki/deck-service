#define DECK_BRIDGE_UNIT_TEST
#include "../cpp_bridge/deck_recommend_c.cpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>

namespace {

template <typename Fn>
void expect_error(Fn&& fn, std::string_view expected) {
    try {
        fn();
        assert(false && "expected an exception");
    } catch (const std::exception& error) {
        assert(std::string_view(error.what()).find(expected) != std::string_view::npos);
    }
}

template <typename Fn>
void expect_any_error(Fn&& fn) {
    try {
        fn();
        assert(false && "expected an exception");
    } catch (const std::exception&) {
    }
}

void expect_c_error(const char* error, std::string_view expected) {
    assert(error != nullptr);
    assert(std::string_view(error).find(expected) != std::string_view::npos);
    deck_recommend_free_string(error);
}

std::string minimal_userdata() {
    return R"({
        "userGamedata":{"userId":1},
        "userAreas":[],
        "userCards":[],
        "userChallengeLiveSoloDecks":[],
        "userCharacters":[],
        "userDecks":[],
        "userHonors":[],
        "userMysekaiCanvases":[],
        "userMysekaiFixtureGameCharacterPerformanceBonuses":[],
        "userMysekaiGates":[]
    })";
}

json_doc parse(std::string_view text) {
    return parse_json_bytes(text.data(), text.size(), "unit test JSON");
}

void test_json_helpers() {
    assert(hash_userdata_payload("") == "cbf29ce484222325");
    assert(ends_with_json_suffix("cards.json"));
    assert(ends_with_json_suffix("cards.JSON"));
    assert(!ends_with_json_suffix("json"));
    assert(normalize_masterdata_key("dir\\cards.JSON") == "cards");
    assert(normalize_masterdata_key("cards") == "cards");

    auto doc = parse(R"({"string":"value","array":[1],"number":1,"real":1.5,"bool":true,"null":null})");
    auto root = doc.root();
    assert(extract_json_string_or_dump(root["string"]) == "value");
    assert(extract_json_string_or_dump(root["array"]) == "[1]");
    assert(json_type_name(root) == "object");
    assert(json_type_name(root["array"]) == "array");
    assert(json_type_name(root["string"]) == "string");
    assert(json_type_name(root["number"]) == "integer");
    assert(json_type_name(root["real"]) == "other");
    assert(json_type_name(root["null"]) == "null");
    assert(json_opt<int>(root, "number") == 1);
    assert(!json_opt<int>(root, "missing").has_value());
    assert(context_value_or_json(root, "string", "forced", 6, "value") == "forced");
    assert(context_value_or_json(root, "string", nullptr, 0, "value") == "value");
    expect_error(
        [&] { context_value_or_json(root, "missing", nullptr, 0, "value"); },
        "value is required"
    );
    expect_error([&] { require_string_field(root, "missing"); }, "missing is required");
    expect_error([&] { require_int_field(root, "string"); }, "string is required");
    assert(has_int_field(root, "number"));
    assert(!has_int_field(root, "null"));

    expect_error(
        [] { parse_json_bytes(nullptr, 0, "empty"); },
        "empty JSON input"
    );
}

DeckDetail sample_deck_detail() {
    DeckDetail detail{};
    detail.power = {100, 20, 30, 40, 50, 60, 300};
    detail.eventBonus = 25.5;
    detail.supportDeckBonus = 12.5;
    detail.multiLiveScoreUp = 130.5;

    DeckCardDetail card{};
    card.cardId = 10;
    card.level = 60;
    card.skillLevel = 4;
    card.masterRank = 5;
    card.power = {100, 20, 30, 40, 50, 240};
    card.eventBonus = 25.5;
    card.skill.scoreUp = 100.5;
    card.skill.lifeRecovery = 500;
    card.episode1Read = true;
    card.episode2Read = true;
    card.afterTraining = true;
    card.defaultImage = mapEnum(EnumMap::defaultImage, "special_training");
    card.hasCanvasBonus = true;
    detail.cards.push_back(card);

    CardDetail support{};
    support.cardId = 20;
    support.supportDeckBonus = 12.5;
    support.skillLevel = 3;
    support.masterRank = 2;
    support.level = 50;
    support.afterTraining = false;
    support.defaultImage = mapEnum(EnumMap::defaultImage, "original");
    detail.supportDeckCards = std::vector<CardDetail>{support};
    return detail;
}

void test_result_serializers() {
    auto detail = sample_deck_detail();

    MutableJsonDoc detail_doc;
    auto detail_json = dump_mutable_json(deck_detail_to_json(detail_doc.get(), detail));
    assert(detail_json.find("\"eventBonus\":25.5") != std::string::npos);
    assert(detail_json.find("\"cardId\":10") != std::string::npos);

    LiveDetail live{123456, 120.5, 1000, 900, detail};
    MutableJsonDoc live_doc;
    auto live_json = dump_mutable_json(live_detail_to_json(live_doc.get(), live));
    assert(live_json.find("\"score\":123456") != std::string::npos);
    assert(live_json.find("\"deck\"") != std::string::npos);

    RecommendDeck recommendation{};
    static_cast<DeckDetail&>(recommendation) = detail;
    recommendation.score = 500000;
    recommendation.liveScore = 400000;
    recommendation.mysekaiEventPoint = 300000;
    recommendation.multiLiveScoreUp = 130.5;

    MutableJsonDoc recommendation_doc;
    auto recommendation_json = dump_mutable_json(
        recommend_deck_to_json(recommendation_doc.get(), recommendation)
    );
    assert(recommendation_json.find("\"support_deck_cards\"") != std::string::npos);
    assert(recommendation_json.find("\"cards\"") != std::string::npos);

    auto result = SekaiDeckRecommendC::serialize_recommendation_result(
        {recommendation},
        1.25
    );
    assert(result.find("\"decks\"") != std::string::npos);
    assert(result.find("\"cost_ms\":1.25") != std::string::npos);
}

void test_chart_options() {
    // Six skills 8 s apart, a tap inside each window and one exactly at its end.
    std::string chart = "#00002: 4\\n#BPM01: 120\\n#00008: 01\\n";
    for (int k = 0; k < 6; ++k) {
        const int bar = 4 * k + 1;
        auto line = [&](int offset, const std::string& rest) {
            const auto number = std::to_string(bar + offset);
            chart += "#" + std::string(3 - number.size(), '0') + number + rest + "\\n";
        };
        line(0, "10: 41");
        line(1, "12: 11");
        line(2, "12: 0011");
    }
    const int expert = mapEnum(EnumMap::musicDifficulty, "expert");
    MasterData masterdata{};
    masterdata.musicDifficulties.push_back(MusicDifficulty{1, 7, expert, 5, 0, 12});
    auto apply = [&](const std::string& options, const char* live_type, DeckRecommendConfig& config,
                     double auto_coefficient = AutoScorePolicy::baseline) {
        config.musicId = 7;
        config.musicDiff = expert;
        auto doc = parse(options.c_str());
        return SekaiDeckRecommendC::apply_chart_options(
            config, doc.root(), masterdata, mapEnum(EnumMap::liveType, live_type), auto_coefficient
        );
    };
    const std::string with_chart = R"({"micro_options":{"enabled":true,"success_rate":0.5},"music_chart":")" + chart + "\"}";

    DeckRecommendConfig solo{};
    auto outcome = apply(with_chart, "solo", solo);
    assert(outcome && outcome->scorer && !outcome->error && outcome->micro && !outcome->is_multi);
    assert(solo.chartScorer == outcome->scorer && solo.microTiming);
    assert(outcome->scorer->getMicroPoints().size() == 6);
    auto json = SekaiDeckRecommendC::serialize_recommendation_result({}, 1.0, AutoScorePolicy::baseline, outcome);
    assert(json.find("\"score_source\":\"chart\"") != std::string::npos);
    assert(json.find("\"chart_error\":null,\"chart_error_code\":null") != std::string::npos);
    assert(json.find("\"note_type\":\"normal\"") != std::string::npos);
    assert(json.find("\"success_rate\":0.5") != std::string::npos);

    // The limited-time auto live coefficient applies to the chart's coefficients too.
    DeckRecommendConfig auto_live{};
    auto limited = apply(with_chart, "auto", auto_live, 1.0);
    assert(limited && limited->scorer && !limited->micro);
    const auto normal_meta = outcome->scorer->applyTo(MusicMeta{});
    const auto limited_meta = limited->scorer->applyTo(MusicMeta{});
    assert(std::abs(normal_meta.base_score_auto - 0.7) < 1e-9);
    assert(std::abs(limited_meta.base_score_auto - 1.0) < 1e-9);
    assert(limited_meta.base_score == normal_meta.base_score);

    DeckRecommendConfig broken{};
    auto failed = apply(R"({"music_chart":"x"})", "solo", broken);
    assert(failed && !failed->scorer && failed->error && !broken.chartScorer);
    json = SekaiDeckRecommendC::serialize_recommendation_result({}, 1.0, AutoScorePolicy::baseline, failed);
    assert(json.find("\"score_source\":\"music_metas\"") != std::string::npos);
    assert(json.find("\"chart_error\":\"Invalid chart") != std::string::npos);
    assert(json.find("\"chart_error_code\":\"parse_failed\"") != std::string::npos);
    masterdata.musicDifficulties[0].totalNoteCount = 13;
    DeckRecommendConfig mismatched{};
    failed = apply(with_chart, "solo", mismatched);
    assert(failed && failed->error && failed->error->code() == std::string("note_count_mismatch"));
    masterdata.musicDifficulties.clear();
    failed = apply(with_chart, "solo", mismatched);
    assert(failed && failed->error && failed->error->code() == std::string("music_not_found"));

    DeckRecommendConfig absent{};
    assert(!apply("{}", "solo", absent));
    json = SekaiDeckRecommendC::serialize_recommendation_result({}, 1.0);
    assert(json.find("score_source") == std::string::npos);

    RecommendDeck deck{};
    deck.chartScore = ChartScoreDetail{.score = 5, .scoreMin = 4, .scoreMax = 6, .microScore = 7};
    MutableJsonDoc doc;
    json = dump_mutable_json(recommend_deck_to_json(doc.get(), deck));
    assert(json.find(R"("chart_score":{"score":5,"score_min":4,"score_max":6,"micro_score":7,"micro_score_max":null})") != std::string::npos);
}

void test_live_skill_parser() {
    auto empty = parse(R"({})");
    assert(!parse_live_skills(empty.root()).has_value());

    auto valid = parse(R"({"skills":[{"seq":1,"cardId":10},{"card_id":20}]})");
    auto skills = parse_live_skills(valid.root());
    assert(skills.has_value());
    assert(skills->size() == 2);
    assert(skills->at(0).seq == 1);
    assert(skills->at(1).cardId == 20);

    auto not_array = parse(R"({"skills":{}})");
    expect_error([&] { parse_live_skills(not_array.root()); }, "must be an array");
    auto bad_entry = parse(R"({"skills":[1]})");
    expect_error([&] { parse_live_skills(bad_entry.root()); }, "must be objects");
    auto missing_card = parse(R"({"skills":[{}]})");
    expect_error([&] { parse_live_skills(missing_card.root()); }, "require cardId");
}

void test_configuration_helpers() {
    auto masterdata = std::make_shared<MasterData>();
    Card card{};
    card.id = 10;
    masterdata->cards.push_back(card);
    Event event{};
    event.id = 20;
    masterdata->events.push_back(event);

    auto musicmetas = std::make_shared<MusicMetas>();
    MusicMeta meta{};
    meta.music_id = 1;
    meta.difficulty = mapEnum(EnumMap::musicDifficulty, "master");
    musicmetas->metas.push_back(meta);
    DataProvider provider{
        Region::JP,
        masterdata,
        std::make_shared<UserData>(),
        musicmetas,
    };

    auto options_doc = parse(R"({
        "target":"power",
        "algorithm":"dfs-ga",
        "music_id":1,
        "music_diff":"master",
        "limit":2,
        "member":5,
        "fixed_cards":[10],
        "fixed_characters":[1,2],
        "forcedLeaderCharacterId":3,
        "skill_reference_choose_strategy":"min",
        "skill_order_choose_strategy":"specific",
        "specific_skill_order":[4,3,2,1,0],
        "multi_live_teammate_score_up":100,
        "multi_live_teammate_power":200000,
        "multi_live_score_up_lower_bound":10.5,
        "rarity_1_config":{"level":20},
        "single_card_configs":[{"card_id":10,"skill_level":4}],
        "support_master_max":true,
        "support_skill_max":true,
        "sa_options":{
            "run_num":2,
            "seed":1,
            "max_iter":2,
            "max_no_improve_iter":2,
            "time_limit_ms":1,
            "start_temprature":2.0,
            "cooling_rate":0.5,
            "debug":true
        },
        "ga_options":{
            "seed":1,
            "debug":true,
            "max_iter":2,
            "max_no_improve_iter":2,
            "pop_size":4,
            "parent_size":2,
            "elite_size":1,
            "crossover_rate":0.5,
            "base_mutation_rate":0.2,
            "no_improve_iter_to_mutation_rate":0.3
        }
    })");
    auto options = options_doc.root();

    DeckRecommendConfig config{};
    SekaiDeckRecommendC::apply_target_options(config, options, false);
    assert(config.target == RecommendTarget::Power);
    SekaiDeckRecommendC::apply_target_options(config, options, true);
    assert(config.target == RecommendTarget::Mysekai);
    SekaiDeckRecommendC::apply_algorithm_options(config, options, false);
    assert(config.algorithm == RecommendAlgorithm::DFS_GA);
    SekaiDeckRecommendC::apply_music_and_size_options(config, options, provider);
    SekaiDeckRecommendC::apply_fixed_card_options(config, options, provider);
    SekaiDeckRecommendC::apply_fixed_character_options(config, options, false);
    SekaiDeckRecommendC::apply_forced_leader_option(config, options);
    SekaiDeckRecommendC::apply_skill_strategy_options(config, options);
    SekaiDeckRecommendC::apply_multi_live_options(
        config,
        options,
        mapEnum(EnumMap::liveType, "multi")
    );
    SekaiDeckRecommendC::apply_card_options(config, options);
    SekaiDeckRecommendC::apply_sa_options(config, options);
    SekaiDeckRecommendC::apply_ga_options(config, options);
    SekaiDeckRecommendC::apply_timeout_option(config, options, 6000);
    assert(config.timeout_ms == kMaxRecommendTimeoutMs);
    assert(config.fixedCards == std::vector<int>{10});
    assert(config.forcedLeaderCharacterId == 3);

    assert(parse_multi_unit_bonus_evaluation(options) == MultiUnitBonusEvaluation::ByDeck);
    auto null_evaluation = parse(R"({"multi_unit_bonus_evaluation":null})");
    assert(
        parse_multi_unit_bonus_evaluation(null_evaluation.root())
        == MultiUnitBonusEvaluation::ByDeck
    );
    for (const auto& [name, expected] : {
        std::pair{"by_deck", MultiUnitBonusEvaluation::ByDeck},
        std::pair{"force_on", MultiUnitBonusEvaluation::ForceOn},
        std::pair{"force_off", MultiUnitBonusEvaluation::ForceOff},
    }) {
        auto evaluation = parse(
            std::string(R"({"multi_unit_bonus_evaluation":")") + name + "\"}"
        );
        assert(parse_multi_unit_bonus_evaluation(evaluation.root()) == expected);
    }
    auto invalid_evaluation = parse(R"({"multi_unit_bonus_evaluation":"sometimes"})");
    expect_error(
        [&] { parse_multi_unit_bonus_evaluation(invalid_evaluation.root()); },
        "Invalid multi unit bonus evaluation"
    );
    auto non_string_evaluation = parse(R"({"multi_unit_bonus_evaluation":1})");
    expect_error(
        [&] { parse_multi_unit_bonus_evaluation(non_string_evaluation.root()); },
        "must be a string"
    );

    auto score = parse(R"({"target":"score"})");
    SekaiDeckRecommendC::apply_target_options(config, score.root(), false);
    assert(config.target == RecommendTarget::Score);
    auto skill = parse(R"({"target":"skill"})");
    SekaiDeckRecommendC::apply_target_options(config, skill.root(), false);
    assert(config.target == RecommendTarget::Skill);
    auto bonus = parse(R"({"target":"bonus","target_bonus_list":[10]})");
    SekaiDeckRecommendC::apply_target_options(config, bonus.root(), false);
    assert(config.target == RecommendTarget::Bonus);

    for (const auto& name : {"sa", "dfs", "ga", "dfs_ga", "rl"}) {
        auto algorithm = parse(std::string("{\"algorithm\":\"") + name + "\"}");
        SekaiDeckRecommendC::apply_algorithm_options(config, algorithm.root(), false);
    }
    auto xbb = parse(R"({"algorithm":"xbb"})");
    SekaiDeckRecommendC::apply_algorithm_options(config, xbb.root(), false);
    assert(config.algorithm == RecommendAlgorithm::XBB);

    for (const auto& name : {"average", "max", "min"}) {
        auto strategy = parse(
            std::string("{\"skill_reference_choose_strategy\":\"") + name
            + "\",\"skill_order_choose_strategy\":\"" + name + "\"}"
        );
        SekaiDeckRecommendC::apply_skill_strategy_options(config, strategy.root());
    }

    assert(SekaiDeckRecommendC::resolve_region("jp") == Region::JP);
    expect_error(
        [] { SekaiDeckRecommendC::resolve_region("invalid"); },
        "Invalid region"
    );
    auto live = parse(R"({"live_type":"mysekai"})");
    auto context = SekaiDeckRecommendC::resolve_live_context(live.root());
    assert(context.is_mysekai);
    assert(!context.is_challenge);
    assert(SekaiDeckRecommendC::resolve_event_id(options, provider, true) == 0);
    auto event_options = parse(R"({"event_id":20})");
    assert(SekaiDeckRecommendC::resolve_event_id(event_options.root(), provider, false) == 20);
    assert(SekaiDeckRecommendC::resolve_challenge_character_id(options, false) == 0);
    assert(SekaiDeckRecommendC::resolve_world_bloom_character_id(options, provider, 0) == 0);
    assert(SekaiDeckRecommendC::resolve_support_event_id(event_options.root(), *masterdata) == 20);

    auto support_character = parse(R"({"forced_leader_character_id":21})");
    assert(SekaiDeckRecommendC::resolve_support_character_id(support_character.root()) == 21);
    auto support_character_camel = parse(R"({"forcedLeaderCharacterId":22})");
    assert(SekaiDeckRecommendC::resolve_support_character_id(support_character_camel.root()) == 22);
}

void test_validation_paths() {
    auto masterdata = std::make_shared<MasterData>();
    WorldBloom world_bloom{};
    world_bloom.eventId = 20;
    world_bloom.gameCharacterId = 21;
    masterdata->worldBlooms.push_back(world_bloom);

    DataProvider provider{
        Region::JP,
        masterdata,
        std::make_shared<UserData>(),
        std::make_shared<MusicMetas>(),
    };
    DeckRecommendConfig config{};

    auto empty = parse(R"({})");
    SekaiDeckRecommendC::apply_custom_bonus_support_units(config, empty.root());
    SekaiDeckRecommendC::apply_fixed_card_options(config, empty.root(), provider);
    SekaiDeckRecommendC::apply_fixed_character_options(config, empty.root(), false);
    SekaiDeckRecommendC::apply_forced_leader_option(config, empty.root());
    SekaiDeckRecommendC::apply_sa_options(config, empty.root());
    SekaiDeckRecommendC::apply_ga_options(config, empty.root());
    expect_error(
        [&] { SekaiDeckRecommendC::resolve_live_context(empty.root()); },
        "live_type is required"
    );

    auto bad_support_key = parse(
        R"({"custom_bonus_character_support_units":{"21x":"leo_need"}})"
    );
    expect_error(
        [&] {
            SekaiDeckRecommendC::apply_custom_bonus_support_units(
                config,
                bad_support_key.root()
            );
        },
        "Invalid custom bonus support unit character ID key"
    );

    auto challenge_character = parse(R"({"challenge_live_character_id":21})");
    assert(
        SekaiDeckRecommendC::resolve_challenge_character_id(
            challenge_character.root(),
            true
        ) == 21
    );

    auto invalid_world_bloom_character = parse(R"({"world_bloom_character_id":0})");
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_world_bloom_character_id(
                invalid_world_bloom_character.root(),
                provider,
                20
            );
        },
        "Invalid world bloom character ID"
    );
    auto world_bloom_character = parse(R"({"world_bloom_character_id":21})");
    assert(
        SekaiDeckRecommendC::resolve_world_bloom_character_id(
            world_bloom_character.root(),
            provider,
            20
        ) == 21
    );

    auto third_turn = parse(
        R"({"world_bloom_event_turn":3,"world_bloom_character_id":21})"
    );
    assert(
        SekaiDeckRecommendC::resolve_world_bloom_fake_event_id(
            third_turn.root(),
            provider
        ) > 0
    );
    auto first_turn = parse(
        R"({"world_bloom_event_turn":1,"event_unit":"idol"})"
    );
    assert(
        SekaiDeckRecommendC::resolve_world_bloom_fake_event_id(
            first_turn.root(),
            provider
        ) > 0
    );
    auto unit_attr_event = parse(
        R"({"event_type":"marathon","event_attr":"cool","event_unit":"idol"})"
    );
    assert(
        SekaiDeckRecommendC::resolve_fake_event_id(
            unit_attr_event.root(),
            provider
        ) > 0
    );

    auto finale = parse(
        R"({"world_bloom_finale_turn":3,"world_bloom_character_id":22})"
    );
    assert(
        SekaiDeckRecommendC::resolve_fake_event_id(finale.root(), provider)
        == masterdata->getWorldBloomFakeFinaleEventId(3)
    );
    assert(
        SekaiDeckRecommendC::resolve_world_bloom_character_id(
            finale.root(),
            provider,
            masterdata->getWorldBloomFakeFinaleEventId(3)
        ) == 22
    );
    auto invalid_finale = parse(R"({"world_bloom_finale_turn":1})");
    expect_error(
        [&] { SekaiDeckRecommendC::resolve_fake_event_id(invalid_finale.root(), provider); },
        "Invalid world bloom finale turn"
    );

    expect_error(
        [&] { SekaiDeckRecommendC::resolve_support_event_id(empty.root(), *masterdata); },
        "event_id, world_bloom_event_turn, or world_bloom_finale_turn is required"
    );
    assert(
        SekaiDeckRecommendC::resolve_support_event_id(finale.root(), *masterdata)
        == masterdata->getWorldBloomFakeFinaleEventId(3)
    );
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_support_event_id(
                invalid_finale.root(),
                *masterdata
            );
        },
        "Invalid world bloom finale turn"
    );
    auto invalid_turn = parse(R"({"world_bloom_event_turn":0})");
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_support_event_id(
                invalid_turn.root(),
                *masterdata
            );
        },
        "Invalid world bloom event turn"
    );
    auto third_turn_without_character = parse(R"({"world_bloom_event_turn":3})");
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_support_event_id(
                third_turn_without_character.root(),
                *masterdata
            );
        },
        "world_bloom_character_id is required"
    );
    auto first_turn_without_unit = parse(R"({"world_bloom_event_turn":1})");
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_support_event_id(
                first_turn_without_unit.root(),
                *masterdata
            );
        },
        "event_unit is required"
    );
    auto invalid_unit = parse(
        R"({"world_bloom_event_turn":1,"event_unit":"invalid"})"
    );
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_support_event_id(
                invalid_unit.root(),
                *masterdata
            );
        },
        "Invalid event unit"
    );
    assert(
        SekaiDeckRecommendC::resolve_support_event_id(
            third_turn.root(),
            *masterdata
        ) > 0
    );
    assert(
        SekaiDeckRecommendC::resolve_support_event_id(
            first_turn.root(),
            *masterdata
        ) > 0
    );

    auto challenge_fixed_character = parse(R"({"fixed_characters":[1]})");
    expect_error(
        [&] {
            SekaiDeckRecommendC::apply_fixed_character_options(
                config,
                challenge_fixed_character.root(),
                true
            );
        },
        "fixed_characters is not valid for challenge live"
    );

    expect_error(
        [&] { SekaiDeckRecommendC::resolve_support_character_id(empty.root()); },
        "world_bloom_character_id or forcedLeaderCharacterId is required"
    );
    expect_error(
        [&] {
            SekaiDeckRecommendC::resolve_support_character_id(
                invalid_world_bloom_character.root()
            );
        },
        "Invalid world_bloom_character_id or forcedLeaderCharacterId"
    );

    SekaiDeckRecommendC bridge;
    expect_error(
        [&] { bridge.update_masterdata("", "invalid"); },
        "Invalid region"
    );
    expect_error(
        [&] { bridge.update_musicmetas_file("", "invalid"); },
        "Invalid region"
    );
    expect_error(
        [&] { bridge.attach_cached_userdata(""); },
        "userdata_hash is required"
    );
}

void test_userdata_and_calculation_paths() {
    SekaiDeckRecommendC bridge;
    auto empty = parse(R"({})");
    expect_error(
        [&] { bridge.resolve_userdata(empty.root()); },
        "Either userdata_hash"
    );
    expect_error(
        [&] { bridge.resolve_userdata(empty.root(), "missing", 7); },
        "User data not found"
    );

    auto unknown_hash = parse(R"({"userdata_hash":"missing"})");
    expect_error(
        [&] { bridge.resolve_userdata(unknown_hash.root()); },
        "User data not found"
    );

    auto direct_userdata = parse(
        std::string(R"({"user_data":)") + minimal_userdata() + "}"
    );
    auto userdata = bridge.resolve_userdata(direct_userdata.root());
    assert(userdata != nullptr);

    auto userdata_string = parse(R"({"user_data_str":"not-json"})");
    expect_error(
        [&] { bridge.resolve_userdata(userdata_string.root()); },
        "Failed to load user data from bytes"
    );

    // Inline user data is used for the call only, never cached.
    assert(bridge.userdata_cache.size() == 0);

    // A readable file named by the options is still refused: options come
    // from the network and must not select server-side files.
    const char* userdata_path = "/tmp/deck-service-userdata-unit.json";
    {
        std::ofstream userdata_file(userdata_path);
        userdata_file << minimal_userdata();
    }
    for (const auto& options : {
        std::string(R"({"user_data_file_path":")") + userdata_path + R"("})",
        std::string(R"({"userdata_hash":"x","user_data_file_path":")") + userdata_path + R"("})",
        std::string(R"({"user_data_file_path":null})"),
    }) {
        auto userdata_file = parse(options);
        expect_error(
            [&] { bridge.resolve_userdata(userdata_file.root()); },
            "user_data_file_path is not supported"
        );
        expect_error(
            [&] { bridge.resolve_userdata(userdata_file.root(), "forced", 6); },
            "user_data_file_path is not supported"
        );
    }
    assert(std::remove(userdata_path) == 0);

    auto invalid_region = parse(R"({"region":"invalid"})");
    expect_error(
        [&] { bridge.build_data_provider(invalid_region.root(), false); },
        "Invalid region"
    );

    auto missing_masterdata = parse(
        std::string(R"({"region":"cn","user_data":)") + minimal_userdata() + "}"
    );
    expect_error(
        [&] { bridge.build_data_provider(missing_masterdata.root(), false); },
        "Master data not found"
    );

    shared_region_data_store().set_masterdata(
        Region::KR,
        std::make_shared<MasterData>(), {}
    );
    auto provider_options = parse(
        std::string(R"({"region":"kr","user_data":)") + minimal_userdata() + "}"
    );
    auto provider = bridge.build_data_provider(provider_options.root(), false);
    assert(provider.region == Region::KR);

    shared_region_data_store().set_masterdata(
        Region::EN,
        std::make_shared<MasterData>(), {}
    );
    auto missing_musicmetas = parse(
        std::string(R"({"region":"en","user_data":)") + minimal_userdata() + "}"
    );
    expect_error(
        [&] { bridge.build_data_provider(missing_musicmetas.root(), true); },
        "Music metas not found"
    );

    auto challenge = parse(R"({})");
    expect_error(
        [&] { bridge.resolve_fixed_deck_cards(provider, challenge.root(), "challenge"); },
        "character_id is required"
    );
    expect_error(
        [&] { bridge.resolve_fixed_deck_cards(provider, challenge.root(), "deck"); },
        "deck_id is required"
    );
    expect_error(
        [&] { bridge.resolve_fixed_deck_cards(provider, challenge.root(), "live_full"); },
        "Either deck_id or character_id is required"
    );

    UserCard card{};
    card.userId = 1;
    card.cardId = 1;
    provider.userData->userCards.push_back(card);
    UserChallengeLiveSoloDeck challenge_deck{};
    challenge_deck.characterId = 21;
    challenge_deck.leader = 1;
    provider.userData->userChallengeLiveSoloDecks.push_back(challenge_deck);
    UserDeck deck{};
    deck.deckId = 1;
    deck.member1 = 1;
    deck.member2 = 1;
    deck.member3 = 1;
    deck.member4 = 1;
    deck.member5 = 1;
    provider.userData->userDecks.push_back(deck);

    auto challenge_options = parse(R"({"character_id":21})");
    assert(
        bridge.resolve_fixed_deck_cards(
            provider,
            challenge_options.root(),
            "challenge"
        ).size() == 1
    );
    assert(
        bridge.resolve_fixed_deck_cards(
            provider,
            challenge_options.root(),
            "live_full"
        ).size() == 1
    );
    auto deck_options = parse(R"({"deck_id":1})");
    assert(
        bridge.resolve_fixed_deck_cards(
            provider,
            deck_options.root(),
            "deck"
        ).size() == 5
    );
    assert(
        bridge.resolve_fixed_deck_cards(
            provider,
            deck_options.root(),
            "live_full"
        ).size() == 5
    );
    expect_error(
        [&] { bridge.calculate_fixed_deck_detail(provider, {}); },
        "fixed deck contains no cards"
    );

    expect_any_error(
        [&] { bridge.update_masterdata("/path/that/does/not/exist", "cn"); }
    );
    expect_any_error(
        [&] { bridge.update_musicmetas_file("/path/that/does/not/exist", "cn"); }
    );

    SekaiDeckRecommendC producer;
    auto userdata_hash = producer.cache_userdata(minimal_userdata());
    SekaiDeckRecommendC consumer;
    auto invalid_batch_entry = parse(R"([1])");
    expect_error(
        [&] {
            consumer.recommend_batch(
                invalid_batch_entry.root(),
                0,
                "jp",
                userdata_hash.c_str(),
                2,
                userdata_hash.size()
            );
        },
        "entries must be objects"
    );
}

void test_legacy_update_entry_points() {
    expect_c_error(
        deck_recommend_update_masterdata(nullptr, "", "jp"),
        "handle is required"
    );
    expect_c_error(
        deck_recommend_update_masterdata_from_json(nullptr, "[]", "jp"),
        "must be an object"
    );
    expect_c_error(
        deck_recommend_update_musicmetas(nullptr, "", "jp"),
        "handle is required"
    );
    expect_c_error(
        deck_recommend_update_musicmetas_from_string(nullptr, "", "jp"),
        "Failed to load music metas"
    );

    const char* hash = nullptr;
    expect_c_error(
        deck_recommend_cache_userdata(nullptr, "", &hash),
        "userdata_json is required"
    );
    expect_c_error(
        deck_recommend_attach_cached_userdata(nullptr, ""),
        "userdata_hash is required"
    );
}


DeckRecommendConfig sized_config(int member = 5) {
    DeckRecommendConfig config{};
    config.member = member;
    return config;
}

void test_strict_option_types() {
    auto doc = parse(R"({
        "string":"1","real":1.5,"big":4294967306,"negative_big":-4294967306,
        "bool_int":1,"int":7,"uint_max":2147483647,"ints":[1,"2"],"not_array":3
    })");
    auto root = doc.root();
    expect_error([&] { json_opt<int>(root, "string"); }, "string must be an integer");
    expect_error([&] { json_opt<int>(root, "real"); }, "real must be an integer");
    expect_error([&] { json_opt<int>(root, "big"); }, "big is out of range");
    expect_error([&] { json_opt<int>(root, "negative_big"); }, "negative_big is out of range");
    expect_error([&] { json_opt<bool>(root, "bool_int"); }, "bool_int must be a boolean");
    expect_error([&] { json_opt<std::string>(root, "int"); }, "int must be a string");
    expect_error([&] { json_opt<double>(root, "string"); }, "string must be a number");
    expect_error([&] { json_opt<std::vector<int>>(root, "ints"); }, "ints entries must be an integer");
    expect_error([&] { json_opt<std::vector<int>>(root, "not_array"); }, "not_array must be an array");
    assert(json_opt<int>(root, "uint_max") == std::numeric_limits<int>::max());
    assert(json_opt<double>(root, "int") == 7.0);

    // A truncated 64-bit value must not slip through as a valid small limit.
    MusicMeta meta{};
    meta.music_id = 1;
    meta.difficulty = mapEnum(EnumMap::musicDifficulty, "master");
    auto musicmetas = std::make_shared<MusicMetas>();
    musicmetas->metas.push_back(meta);
    DataProvider provider{Region::JP, std::make_shared<MasterData>(), std::make_shared<UserData>(), musicmetas};
    for (const auto& [extra, expected] : {
        std::pair{R"("limit":4294967306)", "limit is out of range"},
        std::pair{R"("limit":"10")", "limit must be an integer"},
        std::pair{R"("limit":1001)", "Invalid limit"},
        std::pair{R"("member":4294967298)", "member is out of range"},
        std::pair{R"("member":6)", "Invalid member count"},
    }) {
        auto options = parse(
            std::string(R"({"music_id":1,"music_diff":"master",)") + extra + "}"
        );
        DeckRecommendConfig config{};
        expect_error(
            [&] { SekaiDeckRecommendC::apply_music_and_size_options(config, options.root(), provider); },
            expected
        );
    }

    auto card_config = parse(R"({"rarity_1_config":{"level":"20"}})");
    DeckRecommendConfig config{};
    expect_error(
        [&] { SekaiDeckRecommendC::apply_card_options(config, card_config.root()); },
        "level must be an integer"
    );
    for (const auto& [options, expected] : {
        std::pair{R"({"single_card_configs":[1]})", "entries must be objects"},
        std::pair{R"({"single_card_configs":[{"level":1}]})", "require card_id"},
        std::pair{R"({"single_card_configs":[{"card_id":"1"}]})", "card_id must be an integer"},
    }) {
        auto doc_options = parse(options);
        expect_error(
            [&] { SekaiDeckRecommendC::apply_card_options(config, doc_options.root()); },
            expected
        );
    }
}

void test_numeric_option_bounds() {
    for (const auto& [ga, expected] : {
        std::pair{R"({"parent_size":0})", "Invalid ga parent size"},
        std::pair{R"({"parent_size":-1})", "Invalid ga parent size"},
        std::pair{R"({"pop_size":10,"parent_size":11})", "Invalid ga parent size"},
        std::pair{R"({"pop_size":0})", "Invalid ga pop size"},
        std::pair{R"({"pop_size":100001})", "Invalid ga pop size"},
        std::pair{R"({"elite_size":-1})", "Invalid ga elite size"},
        std::pair{R"({"pop_size":10,"parent_size":5,"elite_size":11})", "Invalid ga elite size"},
        std::pair{R"({"max_iter":0})", "Invalid ga max iter"},
        std::pair{R"({"max_no_improve_iter":0})", "Invalid ga max no improve iter"},
        std::pair{R"({"crossover_rate":1.5})", "Invalid ga crossover rate"},
        std::pair{R"({"base_mutation_rate":-0.1})", "Invalid ga base mutation rate"},
        std::pair{R"({"pop_size":"10"})", "pop_size must be an integer"},
    }) {
        auto options = parse(std::string(R"({"ga_options":)") + ga + "}");
        DeckRecommendConfig config{};
        expect_error([&] { SekaiDeckRecommendC::apply_ga_options(config, options.root()); }, expected);
    }
    auto valid_ga = parse(R"({"ga_options":{"pop_size":1,"parent_size":1,"elite_size":1,"seed":null}})");
    DeckRecommendConfig ga_config{};
    SekaiDeckRecommendC::apply_ga_options(ga_config, valid_ga.root());
    assert(ga_config.gaParentSize == 1);
    assert(ga_config.gaSeed == DeckRecommendConfig{}.gaSeed);

    auto sa_type = parse(R"({"sa_options":{"run_num":"2"}})");
    DeckRecommendConfig sa_config{};
    expect_error([&] { SekaiDeckRecommendC::apply_sa_options(sa_config, sa_type.root()); }, "run_num must be an integer");

    for (const auto& [options, expected] : {
        std::pair{R"({"skill_order_choose_strategy":"specific"})", "specific_skill_order is required"},
        std::pair{R"({"skill_order_choose_strategy":"specific","specific_skill_order":[0,1,2]})", "size must equal"},
        std::pair{R"({"skill_order_choose_strategy":"specific","specific_skill_order":[0,1,2,3,5]})", "Invalid specific skill order index"},
        std::pair{R"({"skill_order_choose_strategy":"specific","specific_skill_order":[0,1,2,3,-1]})", "Invalid specific skill order index"},
    }) {
        auto doc = parse(options);
        auto config = sized_config();
        expect_error([&] { SekaiDeckRecommendC::apply_skill_strategy_options(config, doc.root()); }, expected);
    }
    // Haruki Cloud sends an order with a user-chosen non-specific strategy; it is ignored.
    auto ignored = parse(R"({"skill_order_choose_strategy":"max","specific_skill_order":[9,9]})");
    auto max_order = sized_config();
    SekaiDeckRecommendC::apply_skill_strategy_options(max_order, ignored.root());
    assert(max_order.liveSkillOrder == LiveSkillOrder::best);
    assert(!max_order.specificSkillOrder.has_value());
    auto specific = parse(R"({"skill_order_choose_strategy":"specific","specific_skill_order":[2,1,0]})");
    auto three_member = sized_config(3);
    SekaiDeckRecommendC::apply_skill_strategy_options(three_member, specific.root());
    assert(three_member.specificSkillOrder == std::vector<int>({2, 1, 0}));

    const int multi = mapEnum(EnumMap::liveType, "multi");
    for (const auto& [options, expected] : {
        std::pair{R"({"multi_live_teammate_score_up":-1})", "Invalid multi live teammate score up"},
        std::pair{R"({"multi_live_teammate_score_up":1001})", "Invalid multi live teammate score up"},
        std::pair{R"({"multi_live_teammate_power":-1})", "Invalid multi live teammate power"},
        std::pair{R"({"multi_live_teammate_power":10000001})", "Invalid multi live teammate power"},
    }) {
        auto doc = parse(options);
        DeckRecommendConfig config{};
        expect_error([&] { SekaiDeckRecommendC::apply_multi_live_options(config, doc.root(), multi); }, expected);
    }

    std::string long_list = R"({"target":"bonus","target_bonus_list":[)";
    for (int i = 0; i <= static_cast<int>(kMaxTargetBonusListSize); ++i) {
        long_list += (i ? "," : "") + std::to_string(i);
    }
    long_list += "]}";
    for (const auto& [options, expected] : {
        std::pair{long_list, std::string("must not contain more than")},
        std::pair{std::string(R"({"target":"bonus","target_bonus_list":[2000000000]})"), std::string("Invalid target bonus")},
        std::pair{std::string(R"({"target":"bonus","target_bonus_list":[-1]})"), std::string("Invalid target bonus")},
    }) {
        auto doc = parse(options);
        DeckRecommendConfig config{};
        expect_error([&] { SekaiDeckRecommendC::apply_target_options(config, doc.root(), false); }, expected);
    }

    auto seven_skills = parse(R"({"skills":[{"cardId":1},{"cardId":2},{"cardId":3},{"cardId":4},{"cardId":5},{"cardId":6},{"cardId":7}]})");
    expect_error([&] { parse_live_skills(seven_skills.root()); }, "must not contain more than 6");
    auto six_skills = parse(R"({"skills":[{"cardId":1},{"cardId":2},{"cardId":3},{"cardId":4},{"cardId":5},{"cardId":6}]})");
    assert(parse_live_skills(six_skills.root())->size() == 6);
}

void test_input_size_limits() {
    const std::string small = R"({"a":1})";
    expect_error([&] { parse_json_bytes(small.data(), small.size(), "tiny input", 3); }, "tiny input exceeds the 3 byte limit");
    assert(parse_json_bytes(small.data(), small.size(), "tiny input", small.size()).root().is_object());

    // Inline user data beyond the cap is refused before it is parsed.
    const std::string oversized =
        std::string(R"({"user_data_str":")") + std::string(kMaxUserdataBytes + 1, 'a') + "\"}";
    auto oversized_doc = parse_json_bytes(oversized.data(), oversized.size(), "options");
    SekaiDeckRecommendC bridge;
    expect_error([&] { bridge.resolve_userdata(oversized_doc.root()); }, "user data exceeds the 64 MiB limit");

    std::string batch = "[";
    for (std::size_t i = 0; i <= kMaxBatchItems; ++i) {
        batch += i ? ",{}" : "{}";
    }
    batch += "]";
    auto batch_doc = parse(batch);
    expect_error(
        [&] { bridge.recommend_batch(batch_doc.root(), 0, "jp", "hash", 2, 4); },
        "batch recommend accepts at most 256 options"
    );

    // Music metas files: only bounded regular files are read.
    const char* sparse_path = "/tmp/deck-service-musicmetas-sparse.json";
    { std::ofstream sparse(sparse_path); }
    std::filesystem::resize_file(sparse_path, kMaxMusicMetasBytes + 1);
    expect_error([&] { bridge.update_musicmetas_file(sparse_path, "jp"); }, "music metas file exceeds");
    assert(std::remove(sparse_path) == 0);
    expect_error([&] { bridge.update_musicmetas_file("/dev/zero", "jp"); }, "Music metas file not found");
    expect_error([&] { bridge.update_musicmetas_file("/tmp", "jp"); }, "Music metas file not found");
    expect_error([&] { bridge.update_masterdata("/dev/zero", "jp"); }, "Master data directory not found");
}

void test_bounded_userdata_cache() {
    BoundedUserdataCache<int> by_count(2, 1000);
    by_count.put("a", 1, 10);
    by_count.put("b", 2, 10);
    by_count.put("c", 3, 10);
    assert(by_count.size() == 2);
    assert(by_count.find("a") == nullptr);
    assert(*by_count.find("c") == 3);

    BoundedUserdataCache<int> by_bytes(64, 100);
    by_bytes.put("a", 1, 60);
    by_bytes.put("b", 2, 30);
    assert(by_bytes.size() == 2 && by_bytes.bytes() == 90);
    by_bytes.put("c", 3, 30);
    assert(by_bytes.find("a") == nullptr && by_bytes.bytes() == 60);
    by_bytes.put("b", 4, 50);  // replacing an entry re-weighs it
    assert(*by_bytes.find("b") == 4 && by_bytes.bytes() == 80);
    by_bytes.put("huge", 5, 500);  // the newest entry is always kept
    assert(by_bytes.size() == 1 && *by_bytes.find("huge") == 5);

    UserData userdata{};
    userdata.userCards.resize(1000);
    assert(estimate_userdata_bytes(userdata) >= 1000 * sizeof(UserCard));
}

void test_c_api_hardening() {
    expect_c_error(deck_recommend_init_data_path(nullptr), "path is required");
    auto handle = deck_recommend_create();
    assert(handle != nullptr);
    expect_c_error(deck_recommend_update_masterdata(handle, nullptr, "jp"), "base_dir is required");
    expect_c_error(deck_recommend_update_masterdata(handle, "/tmp", nullptr), "region is required");
    expect_c_error(deck_recommend_update_musicmetas(handle, nullptr, "jp"), "file_path is required");
    expect_c_error(deck_recommend_update_musicmetas(handle, "/dev/zero", "jp"), "Music metas file not found");
    expect_c_error(deck_recommend_update_masterdata_from_json(handle, "{}", nullptr), "region is required");

    const char* error = nullptr;
    const std::string with_path = R"({"region":"jp","live_type":"multi","music_id":1,"music_diff":"master","user_data_file_path":"/etc/passwd"})";
    assert(deck_recommend_recommend(handle, with_path.c_str(), &error) == nullptr);
    expect_c_error(error, "user_data_file_path is not supported");

    error = nullptr;
    const std::string wb_path = R"({"region":"jp","user_data_file_path":"/etc/passwd"})";
    assert(deck_recommend_get_world_bloom_support_cards(handle, wb_path.c_str(), &error) == nullptr);
    expect_c_error(error, "user_data_file_path is not supported");

    error = nullptr;
    const std::string calc_path = R"({"region":"jp","mode":"deck","user_data_file_path":"/etc/passwd"})";
    assert(deck_recommend_calculate(handle, calc_path.c_str(), &error) == nullptr);
    expect_c_error(error, "user_data_file_path is not supported");

    // The out-of-memory sentinel is static and must be ignored by free.
    deck_recommend_free_string(kOutOfMemoryError);
    deck_recommend_free_string(nullptr);
    deck_recommend_destroy(handle);
}

} // namespace

void test_limited_auto_policy() {
    AutoScorePolicy policy{1.7999999523162842, {{1000, 2000}, {3000, 4000}}};
    assert(policy.active_coefficient(true, 999) == 0.7);
    assert(policy.active_coefficient(true, 1000) == policy.coefficient);
    assert(policy.active_coefficient(true, 1999) == policy.coefficient);
    assert(policy.active_coefficient(true, 2000) == 0.7);
    assert(policy.active_coefficient(false, 1500) == 0.7);
    assert(policy.active_coefficient(true, 3000) == policy.coefficient);
    assert(policy.active_coefficient(true, 2500) == 0.7);
    SharedRegionDataStore regions;
    regions.set_masterdata(Region::JP, std::make_shared<MasterData>(), policy);
    regions.set_masterdata(Region::CN, std::make_shared<MasterData>(), {});
    assert(regions.auto_score_policy(Region::JP).active_coefficient(true, 1500) == policy.coefficient);
    assert(regions.auto_score_policy(Region::CN).active_coefficient(true, 1500) == 0.7);
    policy.coefficient = 0.699999988079071;
    assert(policy.active_coefficient(true, 1500) == 0.7);
    policy.coefficient = std::numeric_limits<double>::quiet_NaN();
    assert(policy.active_coefficient(true, 1500) == 0.7);
    assert(AutoScorePolicy{}.active_coefficient(true, 1500) == 0.7);
}

void test_memory_event_selection() {
    DataProvider provider{};
    provider.masterData = std::make_shared<MasterData>();
    for (const auto* unit : {"light_sound", "idol", "street", "theme_park", "school_refusal", "piapro"}) {
        const auto options = parse(std::string("{\"event_me_unit\":\"") + unit + "\"}");
        const int event_id = SekaiDeckRecommendC::resolve_event_id(options.root(), provider, false);
        assert(event_id == provider.masterData->getMemoryEventFakeEventId(mapEnum(EnumMap::unit, unit)));
        const auto mysekai = parse(std::string("{\"live_type\":\"mysekai\",\"event_me_unit\":\"") + unit + "\"}");
        assert(SekaiDeckRecommendC::resolve_event_id(mysekai.root(), provider, false) == event_id);
        expect_error([&] { SekaiDeckRecommendC::resolve_event_id(options.root(), provider, true); }, "event_me_unit requires");
    }
    for (const auto* extra : {
        "\"event_id\":220", "\"event_attr\":\"cute\"", "\"event_unit\":\"idol\"",
        "\"world_bloom_event_turn\":1", "\"world_bloom_finale_turn\":3", "\"world_bloom_character_id\":9",
        "\"event_type\":\"world_bloom\"", "\"custom_bonus_attr\":\"cute\"",
        "\"custom_bonus_character_ids\":[9]"
    }) {
        const auto options = parse(std::string("{\"event_me_unit\":\"street\",") + extra + "}");
        expect_error([&] { SekaiDeckRecommendC::resolve_event_id(options.root(), provider, false); }, "event_me_unit requires");
    }
    const auto invalid = parse(R"({"event_me_unit":"invalid"})");
    expect_error([&] { SekaiDeckRecommendC::resolve_event_id(invalid.root(), provider, false); }, "Invalid memory event unit");
}

int main() {
    test_memory_event_selection();
    test_limited_auto_policy();
    test_json_helpers();
    test_result_serializers();
    test_chart_options();
    test_live_skill_parser();
    test_configuration_helpers();
    test_validation_paths();
    test_userdata_and_calculation_paths();
    test_legacy_update_entry_points();
    test_strict_option_types();
    test_numeric_option_bounds();
    test_input_size_limits();
    test_bounded_userdata_cache();
    test_c_api_hardening();
    std::cout << "C++ bridge unit tests passed\n";
    return 0;
}
