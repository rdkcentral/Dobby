/*
* If not stated otherwise in this file or this component's LICENSE file the
* following copyright and licenses apply:
*
* Copyright 2024 Sky UK
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
* http://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*/

// All system and third-party headers must come BEFORE #define private public
// to prevent the macro from mangling standard library internals.
#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <ctemplate/template.h>
#include <json/json.h>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <memory>
#include <utility>
#include <vector>
#include <unistd.h>

// DobbySettingsMock.h pulls in gmock which eventually includes <sstream>;
// it must be included before #define private public.
#include "DobbySettingsMock.h"

// Open up private members of DobbySpecConfig so tests can access
// mDictionary directly and call processSwapLimit.
#define private public
#include "DobbySpecConfig.h"
#include "DobbyTemplate.h"
// Undefine immediately so the macro does not leak into gtest/gmock headers
// below, which can cause hard-to-diagnose build failures on some compilers.
#undef private

// Include both production templates under distinct symbol names so this test
// exercises JSON escaping for standard and DEV_VM builds in one run.
#define ociJsonTemplate ociJsonTemplateStandard
#include "../../../../bundle/lib/source/templates/OciConfigJson1.0.2-dobby.template"
#undef ociJsonTemplate
#define ociJsonTemplate ociJsonTemplateVm
#include "../../../../bundle/lib/source/templates/OciConfigJsonVM1.0.2-dobby.template"
#undef ociJsonTemplate

using ::testing::NiceMock;
using ::testing::Return;

// ── Minimal valid Dobby spec strings ─────────────────────────────────────────

static const char* kSpecMemOnly = R"({
    "version": "1.0",
    "args": ["/bin/true"],
    "cwd": "/",
    "user": { "uid": 1000, "gid": 1000 },
    "memLimit": 2998272
})";

static const char* kSpecWithSwap = R"({
    "version": "1.0",
    "args": ["/bin/true"],
    "cwd": "/",
    "user": { "uid": 1000, "gid": 1000 },
    "memLimit": 2998272,
    "swapLimit": 5996544
})";

static const char* kSpecSwapEqualsLimit = R"({
    "version": "1.0",
    "args": ["/bin/true"],
    "cwd": "/",
    "user": { "uid": 1000, "gid": 1000 },
    "memLimit": 2998272,
    "swapLimit": 2998272
})";

static const char* kSpecSwapBelowLimit = R"({
    "version": "1.0",
    "args": ["/bin/true"],
    "cwd": "/",
    "user": { "uid": 1000, "gid": 1000 },
    "memLimit": 5996544,
    "swapLimit": 0
})";

// ── Spec with capabilities ────────────────────────────────────────────────────

static const char* kSpecWithCapabilities = R"({
    "version": "1.0",
    "args": ["/bin/true"],
    "cwd": "/",
    "user": { "uid": 1000, "gid": 1000 },
    "memLimit": 2998272,
    "capabilities": ["CAP_NET_RAW"]
})";

// ── Inline ctemplate for reading MEM_LIMIT / MEM_SWAP back from the dict ─────
static const char* kMemTemplateName = "test_swap_memory";
static const char* kMemTemplateStr  = "LIMIT={{MEM_LIMIT}} SWAP={{MEM_SWAP}}";

// ── Inline ctemplate for reading NO_NEW_PRIVS back from the dict ─────────────
static const char* kPrivsTemplateName = "test_no_new_privs";
static const char* kPrivsTemplateStr  = "NO_NEW_PRIVS={{NO_NEW_PRIVS}}";
static const char* kSeccompTemplateName = "test_seccomp_names";
static const char* kSeccompTemplateStr = R"({"names":[{{SECCOMP_SYSCALLS}}]})";

static const char* kCwdTemplateName = "test_working_directory";
static const char* kCwdTemplateStr  = "CWD={{WORKING_DIRECTORY}}";

// ── Fixture ───────────────────────────────────────────────────────────────────

class DobbySpecConfigTest : public ::testing::Test
{
protected:
    char mTmpDir[64];

    NiceMock<DobbySettingsMock>* p_settingsMock = nullptr;
    std::shared_ptr<IDobbySettings> mSettings;
    std::shared_ptr<DobbyBundle>    mBundle;

    void SetUp() override
    {
        // Reserve a unique path for the bundle directory.
        // mkdtemp creates the directory; we immediately remove it so that
        // DobbyBundle(path, persist) can create it itself via mkdir().
        std::strcpy(mTmpDir, "/tmp/dobby_spectest_XXXXXX");
        ASSERT_NE(mkdtemp(mTmpDir), nullptr) << "mkdtemp failed";
        ::rmdir(mTmpDir);  // let DobbyBundle create the dir

        // Settings mock – return empty/null for GPU, VPU, plugins.
        p_settingsMock = new NiceMock<DobbySettingsMock>();
        ON_CALL(*p_settingsMock, gpuAccessSettings())
            .WillByDefault(Return(nullptr));
        ON_CALL(*p_settingsMock, vpuAccessSettings())
            .WillByDefault(Return(nullptr));
        ON_CALL(*p_settingsMock, defaultPlugins())
            .WillByDefault(Return(std::vector<std::string>{}));
        ON_CALL(*p_settingsMock, rdkPluginsData())
            .WillByDefault(Return(Json::Value(Json::objectValue)));
        ON_CALL(*p_settingsMock, extraEnvVariables())
            .WillByDefault(Return(std::map<std::string, std::string>{}));

        // Use a no-op deleter; fixture owns the raw pointer.
        mSettings = std::shared_ptr<IDobbySettings>(p_settingsMock,
                        [](IDobbySettings*){});

        // Real DobbyBundle pointing at the temp directory.
        // utils is not used in the constructor body so nullptr is safe.
        mBundle = std::make_shared<DobbyBundle>(
                        std::shared_ptr<const IDobbyUtils>(nullptr),
                        std::string(mTmpDir),
                        /*persist=*/true);

        // Initialise the DobbyTemplate singleton with our settings before any
        // DobbySpecConfig is constructed (parseSpec calls applyAt internally).
        DobbyTemplate::setSettings(mSettings);

        // Register a tiny inline template so we can read MEM_LIMIT / MEM_SWAP
        // from the populated dictionary without parsing the full OCI JSON.
        ctemplate::StringToTemplateCache(
            kMemTemplateName,
            kMemTemplateStr,
            ctemplate::DO_NOT_STRIP);

        // Register template for reading NO_NEW_PRIVS.
        ctemplate::StringToTemplateCache(
            kPrivsTemplateName,
            kPrivsTemplateStr,
            ctemplate::DO_NOT_STRIP);

        ctemplate::StringToTemplateCache(
            kCwdTemplateName,
            kCwdTemplateStr,
            ctemplate::DO_NOT_STRIP);

        ctemplate::StringToTemplateCache(
            kSeccompTemplateName,
            kSeccompTemplateStr,
            ctemplate::DO_NOT_STRIP);
    }

    void TearDown() override
    {
        // Remove any config.json written during the test.
        std::string cfg = std::string(mTmpDir) + "/config.json";
        ::remove(cfg.c_str());
        ::rmdir(mTmpDir);
        delete p_settingsMock;
    }

    std::unique_ptr<DobbySpecConfig> makeConfig(const std::string& specJson)
    {
        return std::make_unique<DobbySpecConfig>(
                    std::shared_ptr<IDobbyUtils>(nullptr),
                    mSettings,
                    mBundle,
                    specJson);
    }

    // Expand the mini template against the config's ctemplate dictionary.
    // Returns e.g. "LIMIT=2998272 SWAP=2998272".
    std::string expandMemTemplate(DobbySpecConfig& cfg)
    {
        std::string out;
        ctemplate::ExpandTemplate(
            kMemTemplateName,
            ctemplate::DO_NOT_STRIP,
            cfg.mDictionary,
            &out);
        return out;
    }

    // Expand the NO_NEW_PRIVS template against the config's dictionary.
    // Returns e.g. "NO_NEW_PRIVS=true" or "NO_NEW_PRIVS=false".
    std::string expandPrivsTemplate(DobbySpecConfig& cfg)
    {
        std::string out;
        ctemplate::ExpandTemplate(
            kPrivsTemplateName,
            ctemplate::DO_NOT_STRIP,
            cfg.mDictionary,
            &out);
        return out;
    }

    std::string expandCwdTemplate(DobbySpecConfig& cfg)
    {
        std::string out;
        ctemplate::ExpandTemplate(
            kCwdTemplateName,
            ctemplate::DO_NOT_STRIP,
            cfg.mDictionary,
            &out);
        return out;
    }
};

// ── Tests ─────────────────────────────────────────────────────────────────────

/**
 * When 'swapLimit' is absent, MEM_SWAP must default to -1 (unlimited) and
 * MEM_LIMIT must be left as the raw memLimit (no zram adjustment applied).
 */
TEST_F(DobbySpecConfigTest, SwapLimit_DefaultsToUnlimited)
{
    auto cfg = makeConfig(kSpecMemOnly);
    EXPECT_TRUE(cfg->isValid());

    EXPECT_EQ(expandMemTemplate(*cfg), "LIMIT=2998272 SWAP=-1");
}

TEST_F(DobbySpecConfigTest, SeccompNamesAreJsonEncoded)
{
    auto cfg = makeConfig(kSpecMemOnly);
    ASSERT_TRUE(cfg->isValid());

    Json::Value seccomp;
    seccomp["defaultAction"] = "SCMP_ACT_ALLOW";
    seccomp["syscalls"]["action"] = "SCMP_ACT_ERRNO";
    seccomp["syscalls"]["names"].append("read\"]},\"hooks\":{}");
    ASSERT_TRUE(cfg->processSeccomp(seccomp, cfg->mDictionary));

    std::string output;
    ASSERT_TRUE(ctemplate::ExpandTemplate(kSeccompTemplateName,
                                          ctemplate::DO_NOT_STRIP,
                                          cfg->mDictionary,
                                          &output));
    Json::Value parsed;
    Json::Reader reader;
    ASSERT_TRUE(reader.parse(output, parsed));
    EXPECT_EQ(parsed["names"].size(), 1u);
    EXPECT_EQ(parsed["names"][0].asString(), "read\"]},\"hooks\":{}");
    EXPECT_FALSE(parsed.isMember("hooks"));
}

TEST_F(DobbySpecConfigTest, PhysicalMemoryLimit_UsesRamShareOfTotalCapacity)
{
    EXPECT_EQ(DobbySpecConfig::calculatePhysicalMemoryLimit(1000, 0.0), 1000);
    EXPECT_EQ(DobbySpecConfig::calculatePhysicalMemoryLimit(1000, 1.0), 500);
    EXPECT_EQ(DobbySpecConfig::calculatePhysicalMemoryLimit(1000, 3.0), 250);
}

/**
 * When 'swapLimit' is greater than 'memLimit', MEM_SWAP must be set to the
 * supplied swap limit independently of MEM_LIMIT.
 */
TEST_F(DobbySpecConfigTest, SwapLimit_SetIndependently)
{
    auto cfg = makeConfig(kSpecWithSwap);
    EXPECT_TRUE(cfg->isValid());

    EXPECT_NE(expandMemTemplate(*cfg).find("SWAP=5996544"), std::string::npos);
}

/**
 * When 'swapLimit' equals 'memLimit' (minimum valid value), parsing must
 * succeed and MEM_SWAP must equal the shared value.
 */
TEST_F(DobbySpecConfigTest, SwapLimit_EqualToMemLimit_Succeeds)
{
    auto cfg = makeConfig(kSpecSwapEqualsLimit);
    EXPECT_TRUE(cfg->isValid());

    EXPECT_NE(expandMemTemplate(*cfg).find("SWAP=2998272"), std::string::npos);
}

/**
 * When 'swapLimit' is below the effective physical memory limit,
 * processSwapLimit must reject the value and parsing must fail.
 */
TEST_F(DobbySpecConfigTest, SwapLimit_LessThanMemLimit_Fails)
{
    auto cfg = makeConfig(kSpecSwapBelowLimit);
    EXPECT_FALSE(cfg->isValid());
}

/**
 * When 'swapLimit' is not an integer, processSwapLimit must return false.
 * Verify by calling the private method directly.
 */
TEST_F(DobbySpecConfigTest, SwapLimit_NonIntegral_Fails)
{
    auto cfg = makeConfig(kSpecMemOnly);

    ctemplate::TemplateDictionary dict("test_nonint");
    Json::Value badSwap("not-a-number");
    EXPECT_FALSE(cfg->processSwapLimit(badSwap, &dict));
}

// ── noNewPrivileges tests ─────────────────────────────────────────────────────

/**
 * When 'capabilities' are specified in the spec, NO_NEW_PRIVS must be set to
 * "false" so that file-based capability inheritance works through execve.
 * This was previously broken on RDK builds (RDKEMW-17605).
 */
TEST_F(DobbySpecConfigTest, Capabilities_SetsNoNewPrivsFalse)
{
    auto cfg = makeConfig(kSpecWithCapabilities);
    EXPECT_TRUE(cfg->isValid());
    EXPECT_EQ(expandPrivsTemplate(*cfg), "NO_NEW_PRIVS=false");
}

/**
 * When no 'capabilities' field is present, NO_NEW_PRIVS must default to "true"
 * (the secure default — disallow privilege escalation).
 */
TEST_F(DobbySpecConfigTest, NoCapabilities_SetsNoNewPrivsTrue)
{
    auto cfg = makeConfig(kSpecMemOnly);
    EXPECT_TRUE(cfg->isValid());
    EXPECT_EQ(expandPrivsTemplate(*cfg), "NO_NEW_PRIVS=true");
}

TEST_F(DobbySpecConfigTest, Cwd_AcceptsAndNormalizesAbsolutePaths)
{
    auto cfg = makeConfig(kSpecMemOnly);
    ASSERT_TRUE(cfg->isValid());

    const std::vector<std::pair<std::string, std::string>> validPaths = {
        {"/", "/"},
        {"/home/app", "/home/app"},
        {"/home/my app", "/home/my app"},
        {"/home/line\nbreak", "/home/line\nbreak"},
        {"/home/caf\xc3\xa9", "/home/caf\xc3\xa9"},
        {"/var/run/my_app", "/var/run/my_app"},
        {"//var///run/my_app/", "/var/run/my_app"},
    };

    for (const auto& path : validPaths)
    {
        ctemplate::TemplateDictionary dict("cwd_test");
        Json::Value value(path.first);
        ASSERT_TRUE(cfg->processCwd(value, &dict)) << path.first;

        std::string out;
        ctemplate::ExpandTemplate(kCwdTemplateName, ctemplate::DO_NOT_STRIP,
                                  &dict, &out);
        EXPECT_EQ(out, "CWD=" + path.second);
    }
}

TEST_F(DobbySpecConfigTest, Cwd_RejectsUnsafeOrMalformedPaths)
{
    auto cfg = makeConfig(kSpecMemOnly);

    std::vector<std::string> invalidPaths = {
        "../../etc/shadow",
        "/tmp/../../",
        "/./bin",
        "bin/sh",
        "",
        std::string("/\0bin", 5),
        std::string("/bin\0/sh", 8),
        std::string("/") + std::string(PATH_MAX - 1, 'a'),
    };

    for (const auto& path : invalidPaths)
    {
        ctemplate::TemplateDictionary dict("cwd_invalid_test");
        Json::Value value(path);
        EXPECT_FALSE(cfg->processCwd(value, &dict))
            << "accepted unsafe cwd with length " << path.size();
    }
}

TEST_F(DobbySpecConfigTest, Cwd_IsOptionalAndDefaultsToContainerRoot)
{
    const std::string specWithoutCwd = R"({
        "version": "1.0",
        "args": ["/bin/true"],
        "user": { "uid": 1000, "gid": 1000 },
        "memLimit": 2998272
    })";

    auto cfg = makeConfig(specWithoutCwd);
    ASSERT_TRUE(cfg->isValid());
    EXPECT_EQ(expandCwdTemplate(*cfg), "CWD=/");
}

TEST_F(DobbySpecConfigTest, MountsAndPluginNames_JsonEscapingForBothTemplates)
{
    const std::string mountType = "tm\"pfs";
    const std::string mountOpt = "ro\", \"rw";
    const std::string legacyName = "legacy\"}, \"injected\": {\"x\":\"";
    const std::string rdkName = "rdk\"}, \"injected\": {\"x\":\"";

    auto cfg = makeConfig(kSpecMemOnly);
    ASSERT_TRUE(cfg->isValid());

    auto* mount = cfg->mDictionary->AddSectionDictionary("MOUNT_SECTION");
    mount->SetValue("MOUNT_DST", "/mnt/test");
    mount->SetValue("MOUNT_TYPE", mountType);
    mount->SetValue("MOUNT_SRC", "src");
    mount->AddSectionDictionary("MOUNT_OPT_SECTION")->SetValue("MOUNT_OPT", mountOpt);

    cfg->mDictionary->ShowSection("ENABLE_LEGACY_PLUGINS");
    auto* legacy = cfg->mDictionary->AddSectionDictionary("DOBBY_PLUGIN_SECTION");
    legacy->SetValue("PLUGIN_NAME", legacyName);
    legacy->SetValue("PLUGIN_DATA", "{}");

    cfg->mDictionary->ShowSection("ENABLE_RDK_PLUGINS");
    auto* rdk = cfg->mDictionary->AddSectionDictionary("RDK_PLUGIN_SECTION");
    rdk->SetValue("RDK_PLUGIN_NAME", rdkName);
    rdk->SetValue("RDK_PLUGIN_REQUIRED", "false");
    rdk->SetValue("RDK_PLUGIN_DEPENDS_ON", "[]");
    rdk->SetValue("RDK_PLUGIN_DATA", "{}");

    const std::pair<const char*, const char*> templateVariants[] = {
        {"test_oci_standard_mount_escape", ociJsonTemplateStandard},
        {"test_oci_vm_mount_escape", ociJsonTemplateVm},
    };

    for (const auto& variant : templateVariants)
    {
        ctemplate::TemplateCache cache;
        ASSERT_TRUE(cache.StringToTemplateCache(variant.first, variant.second,
                                                ctemplate::STRIP_WHITESPACE));
        cache.Freeze();

        std::string rendered;
        ASSERT_TRUE(cache.ExpandNoLoad(variant.first, ctemplate::STRIP_WHITESPACE,
                                       cfg->mDictionary, nullptr, &rendered));

        Json::Value parsed;
        Json::Reader reader;
        ASSERT_TRUE(reader.parse(rendered, parsed))
            << variant.first << ": " << reader.getFormattedErrorMessages();

        const Json::Value& mounts = parsed["mounts"];
        Json::ArrayIndex mountIndex = 0;
        while (mountIndex < mounts.size() &&
               mounts[mountIndex]["destination"].asString() != "/mnt/test")
        {
            ++mountIndex;
        }
        ASSERT_LT(mountIndex, mounts.size()) << variant.first;
        const Json::Value& last = mounts[mountIndex];
        EXPECT_EQ(last["type"].asString(), mountType) << variant.first;
        ASSERT_EQ(last["options"].size(), 1u) << variant.first;
        EXPECT_EQ(last["options"][0].asString(), mountOpt) << variant.first;

        EXPECT_TRUE(parsed["legacyPlugins"].isMember(legacyName)) << variant.first;
        EXPECT_TRUE(parsed["rdkPlugins"].isMember(rdkName)) << variant.first;
        EXPECT_FALSE(parsed["legacyPlugins"].isMember("injected")) << variant.first;
        EXPECT_FALSE(parsed["rdkPlugins"].isMember("injected")) << variant.first;
    }
}

TEST_F(DobbySpecConfigTest, Cwd_JsonEscapingProducesValidConfigForBothTemplates)
{
    const std::string cwd = "/home/my \"quoted\" app\\data";

    Json::Value spec(Json::objectValue);
    spec["version"] = "1.0";
    spec["args"].append("/bin/true");
    spec["cwd"] = cwd;
    spec["user"]["uid"] = 1000;
    spec["user"]["gid"] = 1000;
    spec["memLimit"] = 2998272;

    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    auto cfg = makeConfig(Json::writeString(writer, spec));
    ASSERT_TRUE(cfg->isValid());

    // The selected production build variant must generate a parseable OCI
    // config file with the original cwd value intact.
    std::ifstream generatedConfigFile(std::string(mTmpDir) + "/config.json");
    ASSERT_TRUE(generatedConfigFile.is_open());
    Json::Value generatedConfig;
    Json::Reader generatedConfigReader;
    ASSERT_TRUE(generatedConfigReader.parse(generatedConfigFile, generatedConfig))
        << generatedConfigReader.getFormattedErrorMessages();
    ASSERT_TRUE(generatedConfig["process"].isObject());
    EXPECT_EQ(generatedConfig["process"]["cwd"].asString(), cwd);

    const std::pair<const char*, const char*> templateVariants[] = {
        {"test_oci_standard_cwd_escape", ociJsonTemplateStandard},
        {"test_oci_vm_cwd_escape", ociJsonTemplateVm},
    };

    for (const auto& variant : templateVariants)
    {
        ctemplate::TemplateCache cache;
        ASSERT_TRUE(cache.StringToTemplateCache(variant.first, variant.second,
                                                ctemplate::STRIP_WHITESPACE));
        cache.Freeze();

        std::string renderedConfig;
        ASSERT_TRUE(cache.ExpandNoLoad(variant.first, ctemplate::STRIP_WHITESPACE,
                                       cfg->mDictionary, nullptr, &renderedConfig));

        Json::Value parsedConfig;
        Json::Reader reader;
        ASSERT_TRUE(reader.parse(renderedConfig, parsedConfig))
            << variant.first << ": " << reader.getFormattedErrorMessages();
        ASSERT_TRUE(parsedConfig["process"].isObject());
        EXPECT_EQ(parsedConfig["process"]["cwd"].asString(), cwd)
            << variant.first;
    }
}


