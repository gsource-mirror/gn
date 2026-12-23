// Copyright 2018 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gn/setup.h"

#include <string_view>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/test/scoped_command_line.h"
#include "gn/builder_record.h"
#include "gn/commands.h"
#include "gn/compatibility_level.h"
#include "gn/ffi/session.h"
#include "gn/filesystem_utils.h"
#include "gn/scope_per_file_provider.h"
#include "gn/switches.h"
#include "gn/test_with_scheduler.h"
#include "util/build_config.h"
#include "util/msg_loop.h"

namespace {

using SetupTest = TestWithScheduler;

// A .gn file that only sets the build config.
constexpr char kMinimalDotfile[] = R"(
buildconfig = "//BUILDCONFIG.gn"
)";

// A BUILDCONFIG.gn that makes //:toolchain the default toolchain.
constexpr char kToolchainBuildConfig[] = R"(
set_default_toolchain("//:toolchain")
)";

}  // namespace

static void WriteFile(const base::FilePath& file, std::string_view data) {
  CHECK_EQ(static_cast<int>(data.size()),  // Way smaller than INT_MAX.
           base::WriteFile(file, data.data(), data.size()));
}

// Creates a source root in `temp_dir`, with a .gn file with `dotfile_contents`
// and a BUILDCONFIG.gn with `buildconfig_contents`, and returns its path.
static base::FilePath CreateSourceRoot(
    base::ScopedTempDir* temp_dir,
    std::string_view dotfile_contents = kMinimalDotfile,
    std::string_view buildconfig_contents = "") {
  CHECK(temp_dir->CreateUniqueTempDir());
  base::FilePath path = base::MakeAbsoluteFilePath(temp_dir->GetPath());
  WriteFile(path.Append(FILE_PATH_LITERAL(".gn")), dotfile_contents);
  WriteFile(path.Append(FILE_PATH_LITERAL("BUILDCONFIG.gn")),
            buildconfig_contents);
  return path;
}

static std::string ReadFile(const base::FilePath& file) {
  std::string data;
  CHECK(base::ReadFileToString(file, &data));
  return data;
}

TEST_F(SetupTest, DotGNFileIsGenDep) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir);
  base::FilePath dot_gn_name = in_path.Append(FILE_PATH_LITERAL(".gn"));
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  EXPECT_TRUE(
      setup.DoSetup(FilePathToUTF8(build_temp_dir.GetPath()), true, cmdline));
  std::vector<base::FilePath> gen_deps = g_scheduler->GetGenDependencies();
  ASSERT_EQ(1u, gen_deps.size());
  EXPECT_EQ(gen_deps[0], base::MakeAbsoluteFilePath(dot_gn_name));
}

TEST_F(SetupTest, EmptyScriptExecutableDoesNotGenerateError) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = ""
)";

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));
}

#if defined(OS_WIN)
TEST_F(SetupTest, MissingScriptExeGeneratesSetupErrorOnWindows) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = "this_does_not_exist"
)";

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  Err err;
  EXPECT_FALSE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                    true, cmdline, &err));
  EXPECT_TRUE(err.has_error());
}
#endif  // defined(OS_WIN)

static void RunExtensionCheckTest(std::string extension,
                                  bool success,
                                  const std::string& expected_error_message) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir,
                       "buildconfig = \"//BUILDCONFIG.gn\"\n\
      build_file_extension = \"" +
                           extension + "\"");
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that its status.
  Setup setup;
  Err err;
  EXPECT_EQ(success,
            setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()), true,
                                 cmdline, &err));
  EXPECT_EQ(success, !err.has_error());
}

TEST_F(SetupTest, NoSeparatorInExtension) {
  RunExtensionCheckTest(
      "hello" + std::string(1, base::FilePath::kSeparators[0]) + "world", false,
#if defined(OS_WIN)
      "Build file extension 'hello\\world' cannot contain a path separator"
#else
      "Build file extension 'hello/world' cannot contain a path separator"
#endif
  );
}

TEST_F(SetupTest, Extension) {
  RunExtensionCheckTest("yay", true, "");
}

// Errors in the .gn file must be returned through `err`, since callers print
// it when setup fails.
static void RunDotfileErrorTest(std::string_view dotfile_contents,
                                std::string_view expected_message) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, dotfile_contents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  Setup setup;
  Err err;
  EXPECT_FALSE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                    true, cmdline, &err));
  ASSERT_TRUE(err.has_error());
  EXPECT_EQ(expected_message, err.message());
}

TEST_F(SetupTest, MissingBuildConfig) {
  RunDotfileErrorTest("", "No build config file.");
}

TEST_F(SetupTest, InvalidNinjaRequiredVersion) {
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "ninja_required_version = \"x\"\n",
      "Invalid Ninja version 'x'");
}

TEST_F(SetupTest, ConflictingCheckSettings) {
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "check_targets = []\n"
      "no_check_targets = []\n",
      "Conflicting check settings.");
}

TEST_F(SetupTest, AddExportCompileCommands) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  // Provide a project default export compile command list.
  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
export_compile_commands = [ "//base/*" ]
)";

  // Create a temp directory containing the build.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitch(switches::kRoot, FilePathToUTF8(in_path));

  // Two additions to the compile commands list.
  cmdline.AppendSwitch(switches::kAddExportCompileCommands,
                       "//tools:doom_melon");
  cmdline.AppendSwitch(switches::kAddExportCompileCommands, "//src/gn:*");

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));

  // The export compile commands should have three items.
  const std::vector<LabelPattern>& export_cc = setup.export_compile_commands();
  ASSERT_EQ(3u, export_cc.size());
  EXPECT_EQ("//base/*", export_cc[0].Describe());
  EXPECT_EQ("//tools:doom_melon", export_cc[1].Describe());
  EXPECT_EQ("//src/gn:*", export_cc[2].Describe());
}

TEST_F(SetupTest, NoCheckGeneratedTargets) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  // no_check_generated_targets can be combined with no_check_targets.
  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
no_check_targets = [ "//third_party/*" ]
no_check_generated_targets = [
  "//base:base",
  "//foo/*",
]
)";

  // Create a temp directory containing the build.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitch(switches::kRoot, FilePathToUTF8(in_path));

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));

  ASSERT_TRUE(setup.no_check_patterns());
  EXPECT_EQ(1u, setup.no_check_patterns()->size());
  const std::vector<LabelPattern>& patterns =
      setup.no_check_generated_patterns();
  ASSERT_EQ(2u, patterns.size());
  EXPECT_EQ("//base:base", patterns[0].Describe());
  EXPECT_EQ("//foo/*", patterns[1].Describe());
}

TEST_F(SetupTest, RootPatternsInGnConfig) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  // Provide a default root pattern for all top-level targets from //BUILD.gn
  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
root_patterns = [ "//:*" ]
)";

  // Create a temp directory containing the build.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitch(switches::kRoot, FilePathToUTF8(in_path));

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));

  const std::vector<LabelPattern>& root_patterns =
      setup.build_settings().root_patterns();
  ASSERT_EQ(1u, root_patterns.size());
  EXPECT_EQ("//.:*", root_patterns[0].Describe());
}

TEST_F(SetupTest, RootPatternsOnCommandLineOverrideGnConfig) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  // Provide a default root pattern for only //:foo
  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
root_patterns = [ "//:foo" ]
)";

  // Create a temp directory containing the build.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitch(switches::kRoot, FilePathToUTF8(in_path));

  // Override the default root pattern list.
  cmdline.AppendSwitch(switches::kRootPattern, "//:bar");
  cmdline.AppendSwitch(switches::kRootPattern, "//:qux");

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));

  const std::vector<LabelPattern>& root_patterns =
      setup.build_settings().root_patterns();
  ASSERT_EQ(2u, root_patterns.size());
  EXPECT_EQ("//.:bar", root_patterns[0].Describe());
  EXPECT_EQ("//.:qux", root_patterns[1].Describe());
}

TEST_F(SetupTest, RootPatternsFiltersPatterns) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
root_patterns = [ "//:foo" ]
)";

  const char kBuildConfigContents[] = R"(
set_default_toolchain("//:toolchain")
)";

  const char kBuildGnContents[] = R"(
group("foo") {
  deps = [ ":bar" ]
}

group("bar") {
}

group("zoo") {
}

group("qux") {
}

# Minimal default toolchain definition for this test. Non-functional.
toolchain("toolchain") {
  tool("stamp") {
    command = "stamp"
  }
}
)";

  // Create a temp directory containing the build.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kDotfileContents, kBuildConfigContents);

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), kBuildGnContents);

  cmdline.AppendSwitch(switches::kRoot, FilePathToUTF8(in_path));

  // Create another temp dir for writing the generated files to.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  // Run setup and check that the .gn file is in the scheduler's gen deps.
  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));

  const std::vector<LabelPattern>& root_patterns =
      setup.build_settings().root_patterns();
  ASSERT_EQ(1u, root_patterns.size());
  EXPECT_EQ("//.:foo", root_patterns[0].Describe());

  // Now build the graph, then verify it only includes //:foo and //:bar
  ASSERT_TRUE(setup.Run(cmdline));

  SourceDir top_dir("//");

  const BuilderRecord* foo_record =
      setup.builder().GetRecord(Label(top_dir, "foo", top_dir, "toolchain"));
  const BuilderRecord* bar_record =
      setup.builder().GetRecord(Label(top_dir, "bar", top_dir, "toolchain"));
  const BuilderRecord* qux_record =
      setup.builder().GetRecord(Label(top_dir, "qux", top_dir, "toolchain"));
  const BuilderRecord* zoo_record =
      setup.builder().GetRecord(Label(top_dir, "zoo", top_dir, "toolchain"));

  // All four targets were added as build graph records.
  ASSERT_TRUE(foo_record);
  ASSERT_TRUE(bar_record);
  ASSERT_TRUE(zoo_record);
  ASSERT_TRUE(qux_record);

  // But only foo and bar should be generated in the Ninja plan.
  EXPECT_TRUE(foo_record->should_generate());
  EXPECT_TRUE(bar_record->should_generate());
  EXPECT_FALSE(qux_record->should_generate());
  EXPECT_FALSE(zoo_record->should_generate());
}

TEST_F(SetupTest, ArgsGnRelativeAndAbsoluteImports) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
    buildconfig = "//BUILDCONFIG.gn"
    script_executable = ""
  )";

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  WriteFile(in_path.Append(FILE_PATH_LITERAL("build_defines.gni")),
            "variable1 = true");

  // Create another temp dir and write the args.gn with imports.
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());
  WriteFile(build_temp_dir.GetPath().Append(FILE_PATH_LITERAL("args.gn")), R"(
    import("//build_defines.gni")
    import("params.gni")
  )");
  WriteFile(build_temp_dir.GetPath().Append(FILE_PATH_LITERAL("params.gni")),
            "variable2 = true");

  // Run setup and check that the args.gn imports are in dependency files.
  Setup setup;
  Err err;
  EXPECT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));

  const auto& dependency_files =
      setup.build_settings().build_args().build_args_dependency_files();
  ASSERT_EQ(2u, dependency_files.size());
  const auto dependency_includes_file = [&](std::string_view file_name) {
    return std::any_of(
        dependency_files.begin(), dependency_files.end(),
        [&](const SourceFile& file) { return file.GetName() == file_name; });
  };
  EXPECT_TRUE(dependency_includes_file("build_defines.gni"));
  EXPECT_TRUE(dependency_includes_file("params.gni"));
}

TEST_F(SetupTest, AbsolutePythonPathInsideRootDir) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = ""
)";

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);

  base::FilePath absolute_bin_dir = in_path.Append(FILE_PATH_LITERAL("bin"));
  base::FilePath script_executable =
      absolute_bin_dir.Append(FILE_PATH_LITERAL("python"));

  cmdline.AppendSwitchPath(switches::kRoot, in_path);
  cmdline.AppendSwitchPath(switches::kScriptExecutable, script_executable);

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"));

  // Run setup and check that python_path_is_relative_to_build_dir is true and
  // python_path is relative to the build directory.
  Setup setup;
  Err err;
  EXPECT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_TRUE(setup.build_settings().python_path_is_relative_to_build_dir());
  EXPECT_EQ(setup.build_settings().python_path(),
            base::FilePath(FILE_PATH_LITERAL("../bin/python")));
}

TEST_F(SetupTest, AbsolutePythonPathOutsideRootDir) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = ""
)";

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);

  base::ScopedTempDir other_temp_dir;
  ASSERT_TRUE(other_temp_dir.CreateUniqueTempDir());
  base::FilePath absolute_bin_dir =
      other_temp_dir.GetPath().Append(FILE_PATH_LITERAL("bin"));
  base::FilePath script_executable =
      absolute_bin_dir.Append(FILE_PATH_LITERAL("python"));

  cmdline.AppendSwitchPath(switches::kRoot, in_path);
  cmdline.AppendSwitchPath(switches::kScriptExecutable, script_executable);

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"));

  // Run setup and check that python_path_is_relative_to_build_dir is false and
  // python_path is unchanged (apart from normalization).
  Setup setup;
  Err err;
  EXPECT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_FALSE(setup.build_settings().python_path_is_relative_to_build_dir());
  EXPECT_EQ(setup.build_settings().python_path(),
            script_executable.NormalizePathSeparatorsTo('/'));
}

TEST_F(SetupTest, RelativePythonPath) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = ""
)";

  // Create a temp directory containing a .gn file and a BUILDCONFIG.gn file,
  // pass it as --root.
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);

  base::FilePath relative_bin_dir(FILE_PATH_LITERAL("bin"));
  base::FilePath script_executable =
      relative_bin_dir.Append(FILE_PATH_LITERAL("python"));

#if defined(OS_WIN)
  // On Windows, if script executable is a relative path, then it must exist in
  // either the current directory or PATH with a `.exe` or `.bat` extension,
  // otherwise `FindWindowsPython` fails.
  base::FilePath original_cwd;
  base::GetCurrentDirectory(&original_cwd);

  // Switch to another temporary directory for the test.
  base::ScopedTempDir cwd_temp_dir;
  ASSERT_TRUE(cwd_temp_dir.CreateUniqueTempDir());

  base::FilePath absolute_script_executable = cwd_temp_dir.GetPath()
                                                  .Append(script_executable)
                                                  .ReplaceExtension(u".exe");
  ASSERT_TRUE(base::CreateDirectoryAndGetError(
      absolute_script_executable.DirName(), nullptr));
  WriteFile(absolute_script_executable, "");
  base::SetCurrentDirectory(cwd_temp_dir.GetPath());
#endif

  cmdline.AppendSwitchPath(switches::kRoot, in_path);
  cmdline.AppendSwitchPath(switches::kScriptExecutable, script_executable);

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"));

  // Run setup and check that python_path_is_relative_to_build_dir is false and
  // python_path is made absolute on Windows, and unchanged on other platforms.
  Setup setup;
  Err err;
  EXPECT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_FALSE(setup.build_settings().python_path_is_relative_to_build_dir());

#if defined(OS_WIN)
  EXPECT_EQ(setup.build_settings().python_path(),
            absolute_script_executable.NormalizePathSeparatorsTo('/'));

  // Change back to the original cwd.
  base::SetCurrentDirectory(original_cwd);
#else
  EXPECT_EQ(setup.build_settings().python_path(), script_executable);
#endif
}

TEST_F(SetupTest, SourceRelativeScriptExecutable) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = "//third_party/python/bin/python3"
)";

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"))
                                 .Append(FILE_PATH_LITERAL("default"));

  Setup setup;
  Err err;
  EXPECT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_TRUE(setup.build_settings().python_path_is_relative_to_build_dir());
  EXPECT_EQ(
      setup.build_settings().python_path(),
      base::FilePath(FILE_PATH_LITERAL("../../third_party/python/bin/python3"))
          .NormalizePathSeparatorsTo('/'));
}

TEST_F(SetupTest, ScriptExecutableList) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = [ "//third_party/python/bin/python3", "-s", "-B" ]
)";

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"))
                                 .Append(FILE_PATH_LITERAL("default"));

  Setup setup;
  Err err;
  ASSERT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_TRUE(setup.build_settings().python_path_is_relative_to_build_dir());
  EXPECT_EQ(
      setup.build_settings().python_path(),
      base::FilePath(FILE_PATH_LITERAL("../../third_party/python/bin/python3"))
          .NormalizePathSeparatorsTo('/'));
  std::vector<std::string> expected_args = {"-s", "-B"};
  EXPECT_EQ(setup.build_settings().python_args(), expected_args);
}

TEST_F(SetupTest, ScriptExecutableEmptyList) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = []
)";

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  Setup setup;
  Err err;
  ASSERT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                   true, cmdline, &err));
  EXPECT_TRUE(setup.build_settings().python_path().empty());
  EXPECT_TRUE(setup.build_settings().python_args().empty());
}

TEST_F(SetupTest, ScriptExecutableInvalidValues) {
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "script_executable = 42\n",
      "script_executable must be a string or a list of strings.");
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "script_executable = [ \"//bin/python3\", 42 ]\n",
      "This is not a string.");
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "script_executable = [ \"\", \"-s\" ]\n",
      "Executable path in script_executable list cannot be empty.");
}

TEST_F(SetupTest, ScriptExecutableSwitchOverridesList) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
script_executable = [ "//third_party/python/bin/python3", "-s" ]
)";

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);

  cmdline.AppendSwitchPath(switches::kRoot, in_path);
  cmdline.AppendSwitch(switches::kScriptExecutable, "//bin/python3");

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"));

  Setup setup;
  Err err;
  ASSERT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_EQ(setup.build_settings().python_path(),
            base::FilePath(FILE_PATH_LITERAL("../bin/python3"))
                .NormalizePathSeparatorsTo('/'));
  EXPECT_TRUE(setup.build_settings().python_args().empty());
}

TEST_F(SetupTest, HostOsAndHostCpuInDotFile) {
  base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

  const char kDotfileContents[] = R"(
buildconfig = "//BUILDCONFIG.gn"
assert(host_os != "")
assert(host_cpu != "")
if (host_os != "nonexistent_os") {
  default_args = {
    test_arg = host_os
  }
}
)";

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path = CreateSourceRoot(&in_temp_dir, kDotfileContents);
  cmdline.AppendSwitchPath(switches::kRoot, in_path);

  base::FilePath build_dir = in_path.Append(FILE_PATH_LITERAL("out"))
                                 .Append(FILE_PATH_LITERAL("default"));

  Setup setup;
  Err err;
  EXPECT_TRUE(
      setup.DoSetupWithErr(FilePathToUTF8(build_dir), true, cmdline, &err));
  EXPECT_FALSE(err.has_error());
}

// A test that verifies that generated_file() generation doesn't crash.
// See the commands in builder_record.h regarding metadata walks
// requiring all items in the graph to be fully resolved to run safely.
//
// The test creates a graph that looks like:
//
//    A ---validation-->
//       B --validation-->
//         C --deps-->
//           D_0 --deps-->
//              D_1 --deps--> .. --deps--> D_19
//
// Where A will be finalized (written to the Ninja build plan) early while one
// of D_0 or D_19 is still undefined during the load.
//
// There is a potential race condition because GN loads build files concurrently
// and according to the state transition rules described in builder_record.h,
// A could be finalized as soon as C is defined, even if some of its
// dependencies (D_0 to D_19) are still undefined or being loaded in other
// threads, thus that some of the --deps--> edges between D_n and D_n+1 would be
// nullptr. (see https://crbug.com/gn/566346002 for more details).
//
// A's finalization calls NinjaGeneratedTargetWriter::Run() which delays
// metadata walks if collect_validations_metadata is true. If it didn't do
// that, starting a metadata walk would crash at runtime when trying to
// traverse the nullptr edge.
//
// This test sets --threads=4 to ensure that all dependencies cannot be
// defined when A is finalized. Removing the delay in
// NinjaGeneratedTargetWriter::Run() makes it crash consistently.
//
// The test also verifies that the generated file exists with the right content,
// i.e. that metadata collection was done properly, even if it was delayed.
TEST(GenCommandTest, ValidationMetadataRace) {
  MsgLoop msg_loop;
  base::test::ScopedCommandLine global_cmdline;

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);

  std::string build_gn = R"(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

generated_file("A") {
  outputs = [ "$target_out_dir/A.json" ]
  data_keys = [ "key" ]
  deps = []
  validations = [ ":B" ]
  collect_validations_metadata = true
}

group("B") {
  deps = []
  validations = [ ":C" ]
  metadata = {
    key = [ "value_b" ]
  }
}

group("C") {
  deps = [ ":D_0" ]
  metadata = {
    key = [ "value_c" ]
  }
}
)";

  // Create a chain of groups:
  //  D_0 --deps--> D_1 --deps--> D_2 --deps--> D_3 .... --deps--> D_19
  int chain_length = 20;
  for (int i = 0; i < chain_length; i++) {
    build_gn += "group(\"D_" + std::to_string(i) + "\") {\n";
    if (i < chain_length - 1) {
      build_gn += "  deps = [ \":D_" + std::to_string(i + 1) + "\" ]\n";
    }
    build_gn += "}\n";
  }

  build_gn += R"(
group("default") {
  deps = [ ":A" ]
}
)";

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), build_gn);

  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  global_cmdline.GetProcessCommandLine()->AppendSwitchPath(switches::kRoot,
                                                           in_path);
  global_cmdline.GetProcessCommandLine()->AppendSwitch(
      switches::kFailOnUnusedArgs);
  global_cmdline.GetProcessCommandLine()->AppendSwitch(switches::kQuiet);
  global_cmdline.GetProcessCommandLine()->AppendSwitch(switches::kThreads, "4");

  std::vector<std::string> args;
  args.push_back(FilePathToUTF8(build_temp_dir.GetPath()));

  int exit_code = commands::RunGen(args);
  EXPECT_EQ(0, exit_code);

  // Now verify that the file was written with the right content
  std::string data = ReadFile(
      build_temp_dir.GetPath().Append(FILE_PATH_LITERAL("obj/A.json")));
  EXPECT_EQ(data, "value_c\nvalue_b\n");
}

// A variant of the previous test above where the last
// dependency in the chain will depend on a target that is
// never defined.
//
// The test creates a graph that looks like:
//
//    A ---validation-->
//       B --validation-->
//         C --deps-->
//           D_0 --deps-->
//              D_1 --deps--> .. --deps--> D_19 --> //missing:target
//
// Where //missing:target will never be defined.
//
// The test checks that an error is correctly reported in this case,
// to verify that delaying the metadata collection didn't delay
// proper checks.
TEST(GenCommandTest, ValidationMetadataRaceMissingTarget) {
  MsgLoop msg_loop;
  base::test::ScopedCommandLine global_cmdline;

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);

  std::string build_gn = R"(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

generated_file("A") {
  outputs = [ "$target_out_dir/A.json" ]
  data_keys = [ "key" ]
  deps = []
  validations = [ ":B" ]
  collect_validations_metadata = true
}

group("B") {
  deps = []
  validations = [ ":C" ]
  metadata = {
    key = [ "value_b" ]
  }
}

group("C") {
  deps = [ ":D_0" ]
  metadata = {
    key = [ "value_c" ]
  }
}
)";

  // Create a chain of groups:
  //  D_0 --deps--> D_1 --deps--> D_2 --deps--> D_3 .... --deps--> D_19
  //  Where D_19 depends on a missing target in an existing file.
  int chain_length = 20;
  for (int i = 0; i < chain_length; i++) {
    build_gn += "group(\"D_" + std::to_string(i) + "\") {\n";
    if (i < chain_length - 1) {
      build_gn += "  deps = [ \":D_" + std::to_string(i + 1) + "\" ]\n";
    } else {
      build_gn += "  deps = [ \"//missing:target\" ]\n";
    }
    build_gn += "}\n";
  }

  build_gn += R"(
group("default") {
  deps = [ ":A" ]
}
)";

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), build_gn);

  // Create the missing directory and empty BUILD.gn
  ASSERT_TRUE(
      base::CreateDirectory(in_path.Append(FILE_PATH_LITERAL("missing"))));
  WriteFile(in_path.Append(FILE_PATH_LITERAL("missing/BUILD.gn")), "");

  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  global_cmdline.GetProcessCommandLine()->AppendSwitchPath(switches::kRoot,
                                                           in_path);
  global_cmdline.GetProcessCommandLine()->AppendSwitch(
      switches::kFailOnUnusedArgs);
  global_cmdline.GetProcessCommandLine()->AppendSwitch(switches::kQuiet);
  global_cmdline.GetProcessCommandLine()->AppendSwitch(switches::kThreads, "4");

  std::vector<std::string> args;
  args.push_back(FilePathToUTF8(build_temp_dir.GetPath()));

  {
    // Use a ScopedBufferedOutput class to prevent the test from printing
    // an "ERROR unresolved dependencies." message.
    ScopedBufferedOutput buffered_out;
    int exit_code = commands::RunGen(args);
    EXPECT_NE(0, exit_code);

    auto output_items = buffered_out.GetItems();
    ASSERT_EQ(3u, output_items.size());
    EXPECT_EQ(output_items[0].output, "ERROR ");
    EXPECT_EQ(output_items[0].decoration, DECORATION_RED);
    EXPECT_EQ(output_items[1].output, "Unresolved dependencies.\n");
    EXPECT_EQ(output_items[1].decoration, DECORATION_NONE);
    EXPECT_EQ(
        output_items[2].output,
        "//:D_19(//:toolchain)\n  needs //missing:target(//:toolchain)\n\n");
    EXPECT_EQ(output_items[2].decoration, DECORATION_NONE);
  }
}

namespace {

int RunGenForWalkDepsTest(const base::FilePath& in_path,
                          const base::FilePath& build_path,
                          const std::string& walk_deps) {
  WriteFile(in_path.Append(FILE_PATH_LITERAL(".gn")),
            "buildconfig = \"//BUILDCONFIG.gn\"\n");
  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILDCONFIG.gn")),
            "set_default_toolchain(\"//:toolchain\")\n");
  WriteFile(in_path.Append(FILE_PATH_LITERAL("script.py")), "");
  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}
action("pickle") {
  script = "//script.py"
  outputs = [ "$target_gen_dir/foo.pickle" ]
  metadata = {
    pickle_files = [ "$target_gen_dir/foo.pickle" ]
    pickle_deps = [ ":pickle" ]
  }
}
action("direct_pickle") {
  script = "//script.py"
  outputs = [ "$target_gen_dir/bar.pickle" ]
  metadata = {
    pickle_deps = [ ":direct_pickle" ]
  }
}
group("lib") {
  deps = [ ":pickle" ]
}
generated_file("pickles") {
  outputs = [ "$target_gen_dir/pickles.txt" ]
  data_keys = [ "pickle_files" ]
  dep_keys = [ "pickle_deps" ]
  rebase = root_build_dir
  deps = [ ":direct_pickle" ]
  walk_deps = )" + walk_deps + R"(
}
action("final") {
  script = "//script.py"
  outputs = [ "$target_gen_dir/final.txt" ]
  inputs = [ "$target_gen_dir/pickles.txt" ]
  deps = [ ":pickles" ]
}
group("app") {
  deps = [ ":final", ":lib" ]
}
)");

  base::test::ScopedCommandLine global_cmdline;
  base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
  cmdline->AppendSwitchPath(switches::kRoot, in_path);
  cmdline->AppendSwitch(switches::kQuiet);
  MsgLoop msg_loop;
  return commands::RunGen({FilePathToUTF8(build_path)});
}

}  // namespace

// Tests that walk_deps can form a cycle with deps, that only the targets
// collected through dep_keys become dependencies of the generated_file()
// (once, even if they are also listed in its deps), and that undefined
// walk_deps targets are rejected.
TEST(GenCommandTest, WalkDepsAndDepKeys) {
  base::ScopedTempDir in_temp_dir;
  ASSERT_TRUE(in_temp_dir.CreateUniqueTempDir());
  base::FilePath in_path = base::MakeAbsoluteFilePath(in_temp_dir.GetPath());
  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());
  const base::FilePath& build_path = build_temp_dir.GetPath();

  EXPECT_EQ(0, RunGenForWalkDepsTest(in_path, build_path, "[ \":app\" ]"));
  EXPECT_EQ("gen/foo.pickle\n",
            ReadFile(build_path.Append(FILE_PATH_LITERAL("gen/pickles.txt"))));
  std::string ninja =
      ReadFile(build_path.Append(FILE_PATH_LITERAL("toolchain.ninja")));
  EXPECT_TRUE(
      ninja.contains("build phony/pickles: phony gen/pickles.txt "
                     "phony/direct_pickle phony/pickle\n"))
      << ninja;

  // Undefined target in walk_deps fails resolution.
  ScopedBufferedOutput buffered_out;
  EXPECT_NE(0, RunGenForWalkDepsTest(in_path, build_path, "[ \":missing\" ]"));

  std::string output;
  for (const auto& item : buffered_out.GetItems())
    output += item.output;
  EXPECT_NE(std::string::npos, output.find("needs //:missing(//:toolchain)"))
      << output;
}

#if !defined(OS_WIN)
TEST(GenCommandTest, ScriptExecutableList) {
  MsgLoop msg_loop;
  base::test::ScopedCommandLine global_cmdline;

  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir,
                       "buildconfig = \"//BUILDCONFIG.gn\"\n"
                       "script_executable = [ \"python3\", \"-s\" ]\n",
                       kToolchainBuildConfig);

  WriteFile(in_path.Append(FILE_PATH_LITERAL("check_no_user_site.py")),
            "import sys\n"
            "assert sys.flags.no_user_site == 1\n"
            "if len(sys.argv) > 1:\n"
            "  with open(sys.argv[1] + '.checked', 'w') as f:\n"
            "    f.write('ok')\n"
            "else:\n"
            "  print(sys.flags.no_user_site)\n");

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")),
            R"(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

val = exec_script("check_no_user_site.py", [], "trim string")
assert(val == "1")

action("act") {
  script = "check_no_user_site.py"
  outputs = [ "$target_out_dir/act.out" ]
}
)");

  base::ScopedTempDir build_temp_dir;
  ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

  base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
  cmdline->AppendSwitchPath(switches::kRoot, in_path);
  cmdline->AppendSwitch(switches::kQuiet);
  cmdline->AppendSwitch("ninja-outputs-file", "outputs.json");
  cmdline->AppendSwitch("ninja-outputs-script", "//check_no_user_site.py");

  std::vector<std::string> args = {FilePathToUTF8(build_temp_dir.GetPath())};
  EXPECT_EQ(0, commands::RunGen(args));

  EXPECT_EQ("ok", ReadFile(build_temp_dir.GetPath().Append(
                      FILE_PATH_LITERAL("outputs.json.checked"))));
  std::string toolchain_ninja = ReadFile(
      build_temp_dir.GetPath().Append(FILE_PATH_LITERAL("toolchain.ninja")));
  EXPECT_TRUE(toolchain_ninja.contains("command = python3 -s "));
}
#endif  // !defined(OS_WIN)

TEST_F(SetupTest, CompatibilityLevelInDotfile) {
  auto run_setup = [](std::string_view dotfile_contents,
                      bool expect_check_generated_public_headers) {
    base::CommandLine cmdline(base::CommandLine::NO_PROGRAM);

    base::ScopedTempDir in_temp_dir;
    base::FilePath in_path = CreateSourceRoot(&in_temp_dir, dotfile_contents);
    cmdline.AppendSwitchPath(switches::kRoot, in_path);

    base::ScopedTempDir build_temp_dir;
    ASSERT_TRUE(build_temp_dir.CreateUniqueTempDir());

    Setup setup;
    Err err;
    ASSERT_TRUE(setup.DoSetupWithErr(FilePathToUTF8(build_temp_dir.GetPath()),
                                     true, cmdline, &err))
        << err.message();
    EXPECT_FALSE(err.has_error());
    EXPECT_TRUE(setup.build_settings().SupportsCompatibilityLevel(
        CompatibilityLevel::kInitial));
    EXPECT_EQ(expect_check_generated_public_headers,
              setup.build_settings().SupportsCompatibilityLevel(
                  CompatibilityLevel::kCheckGeneratedPublicHeaders));
  };

  run_setup(kMinimalDotfile, true);
  run_setup(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "compatibility_level = " +
          std::to_string(CompatibilityLevel::kCurrent) + "\n",
      true);
  run_setup(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "compatibility_level = " +
          std::to_string(CompatibilityLevel::kInitial) + "\n",
      false);
}

TEST_F(SetupTest, InvalidCompatibilityLevelInDotfile) {
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "compatibility_level = \"x\"\n",
      "This is not a integer.");
  RunDotfileErrorTest(
      "buildconfig = \"//BUILDCONFIG.gn\"\n"
      "compatibility_level = -1\n",
      "Invalid compatibility_level -1 (must be >= 0).");
}

TEST(GenCommandTest, CheckGeneratedPublicHeadersCompatibilityLevel) {
  auto run_gen = [](bool legacy_level, std::string* consumer_ninja) -> int {
    std::string dotfile =
        "buildconfig = \"//BUILDCONFIG.gn\"\n"
        "script_executable = \"\"\n";
    if (legacy_level) {
      dotfile +=
          "compatibility_level = " +
          std::to_string(CompatibilityLevel::kCheckGeneratedPublicHeaders - 1) +
          "\n";
    }
    base::ScopedTempDir in_temp_dir;
    base::FilePath in_path =
        CreateSourceRoot(&in_temp_dir, dotfile, kToolchainBuildConfig);
    WriteFile(in_path.Append(FILE_PATH_LITERAL("script.py")), "");
    WriteFile(in_path.Append(FILE_PATH_LITERAL("consumer.cc")), "");
    WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"(
toolchain("toolchain") {
  tool("cxx") {
    command = "cxx"
    outputs = [ "{{source_out_dir}}/{{source_file_part}}.o" ]
  }
  tool("stamp") {
    command = "touch {{output}}"
  }
}

action("gen") {
  script = "//script.py"
  outputs = [ "$target_gen_dir/gen.h" ]
}

source_set("pub") {
  public = [ "$target_gen_dir/gen.h" ]
}

source_set("strict_priv") {
  sources = [ "$target_gen_dir/gen.h" ]
  deps = [ ":gen" ]
}

source_set("consumer") {
  sources = [ "consumer.cc" ]
  deps = [ ":strict_priv" ]
}

group("default") {
  deps = [
    ":consumer",
    ":pub",
    ":strict_priv",
  ]
}
)");

    base::ScopedTempDir build_temp_dir;
    CHECK(build_temp_dir.CreateUniqueTempDir());

    base::test::ScopedCommandLine global_cmdline;
    base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
    cmdline->AppendSwitchPath(switches::kRoot, in_path);
    cmdline->AppendSwitch(switches::kQuiet);
    MsgLoop msg_loop;
    int result = commands::RunGen({FilePathToUTF8(build_temp_dir.GetPath())});
    if (result == 0 && consumer_ninja) {
      *consumer_ninja = ReadFile(build_temp_dir.GetPath().Append(
          FILE_PATH_LITERAL("obj/consumer.ninja")));
    }
    return result;
  };

  {
    ScopedBufferedOutput buffered_out;
    EXPECT_NE(0, run_gen(/*legacy_level=*/false, nullptr));
    std::string output;
    for (const auto& item : buffered_out.GetItems())
      output += item.output;
    EXPECT_TRUE(output.contains("//:pub")) << output;
    EXPECT_TRUE(output.contains("not generated by any public_deps")) << output;
    EXPECT_TRUE(output.contains("//:strict_priv")) << output;
    EXPECT_TRUE(output.contains("generated by a private dependency")) << output;
  }

  std::string consumer_ninja;
  EXPECT_EQ(0, run_gen(/*legacy_level=*/true, &consumer_ninja));
  EXPECT_TRUE(consumer_ninja.contains("|| phony/gen")) << consumer_ninja;
}

// Verifies that Starlark config rules are emitted directly into build.ninja
// sorted by label (as per-config subninja files for actions, or inline for
// phony-only configs) without writing toolchain.ninja for targetless
// toolchains, while empty, built-in, and unreferenced configs are omitted.
TEST(GenCommandTest, ToolchainIndependentConfigRules) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("a.txt")), "");
  WriteFile(in_path.Append(FILE_PATH_LITERAL("b.txt")), "");
  WriteFile(in_path.Append(FILE_PATH_LITERAL("config.scl")), R"(
load("//builtins:rules.scl", _config = "config")

def _action_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".out")
    ctx.actions.run(outputs = [out], executable = "tool", mnemonic = "CONFIG")
    return [DefaultInfo(files = depset([out]))]

def _phony_impl(ctx):
    return [DefaultInfo(files = depset(ctx.files.srcs))]

def _empty_impl(ctx):
    return []

action_config = rule(implementation = _action_impl, parent = _config)
phony_config = rule(
    implementation = _phony_impl,
    parent = _config,
    attrs = {"srcs": attr.label_list(allow_files = True)},
)
empty_config = rule(implementation = _empty_impl, parent = _config)
)");
  // //:consumer depends on //pkg:target across packages to verify BUILD.scl
  // default private visibility.
  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"gn(
load(":config.scl", "action_config", "empty_config", "phony_config")

if (current_toolchain == default_toolchain) {
  toolchain("toolchain") {
    tool("stamp") {
      command = "touch {{output}}"
    }
  }
  toolchain("other") {}
  toolchain("empty_tc") {}
  toolchain("builtin_tc") {}

  group("root") {
    # Listed out of label order to check deterministic sorting in build.ninja.
    public_configs = [
      ":phony_only(//:other)",
      ":emitting",
      ":emitting(//:other)",
      ":empty(//:empty_tc)",
      ":builtin(//:builtin_tc)",
    ]
  }
}

action_config("emitting") {}
action_config("unused") {}
phony_config("phony_only") {
  srcs = [ "a.txt", "b.txt" ]
}
empty_config("empty") {}
config("builtin") {}
)gn");

  base::FilePath build_path = in_path.Append(FILE_PATH_LITERAL("out"));
  base::test::ScopedCommandLine global_cmdline;
  base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
  cmdline->AppendSwitchPath(switches::kRoot, in_path);
  cmdline->AppendSwitch(switches::kQuiet);
  MsgLoop msg_loop;
  ASSERT_EQ(0, commands::RunGen({FilePathToUTF8(build_path)}));

  // Sorted by label (dir, name, toolchain_dir, toolchain_name), so //:other
  // precedes //:toolchain for :emitting.
  std::string build_ninja =
      ReadFile(build_path.Append(FILE_PATH_LITERAL("build.ninja")));
  EXPECT_TRUE(build_ninja.contains(
      "\nsubninja toolchain.ninja\n"
      "\n"
      "subninja other/obj/emitting.ninja\n"
      "subninja obj/emitting.ninja\n"
      "build phony/other/$:phony_only_0: phony ../a.txt ../b.txt\n"
      "\n"))
      << build_ninja;
  EXPECT_FALSE(ReadFile(build_path.Append(FILE_PATH_LITERAL("toolchain.ninja")))
                   .contains("emitting"));

  EXPECT_TRUE(
      ReadFile(build_path.Append(FILE_PATH_LITERAL("other/obj/emitting.ninja")))
          .contains("build other/obj/emitting/emitting.out:"));
  EXPECT_TRUE(
      ReadFile(build_path.Append(FILE_PATH_LITERAL("obj/emitting.ninja")))
          .contains("build obj/emitting/emitting.out:"));

  for (const char* absent : {
           "other/obj/phony_only.ninja",
           "obj/unused.ninja",
           "other/toolchain.ninja",
           "empty_tc/toolchain.ninja",
           "builtin_tc/toolchain.ninja",
       }) {
    EXPECT_FALSE(base::PathExists(build_path.AppendASCII(absent))) << absent;
  }
}

// Verifies that async Starlark resolution (`STATE_RESOLVING`) handles a mutual
// validation cycle and makes worker-computed `dependency_output_alias` visible
// to dependents.
TEST(GenCommandTest, AsyncStarlarkRuleValidationCycle) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("rules.scl")), R"scl(
load("//builtins:rules.scl", _group = "group")

TagInfo = provider(fields = ["tag"])

def _impl(ctx):
    tag = ",".join([d[TagInfo].tag for d in ctx.attr.deps] + [ctx.label.name])
    out = ctx.actions.declare_file(ctx.label.name + ".tag")
    ctx.actions.write(output = out, content = tag)
    return [DefaultInfo(files = depset([out])), TagInfo(tag = tag)]

tagged = rule(implementation = _impl, parent = _group)
)scl");
  // //:consumer depends on //pkg:target across packages to verify BUILD.scl
  // default private visibility.
  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"gn(
load(":rules.scl", "tagged")

toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

tagged("primary") {
  validations = [ ":validator" ]
}

tagged("validator") {
  deps = [ ":primary" ]
}
)gn");

  base::FilePath build_path = in_path.Append(FILE_PATH_LITERAL("out"));
  base::test::ScopedCommandLine global_cmdline;
  base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
  cmdline->AppendSwitchPath(switches::kRoot, in_path);
  cmdline->AppendSwitch(switches::kQuiet);
  MsgLoop msg_loop;
  ASSERT_EQ(0, commands::RunGen({FilePathToUTF8(build_path)}));

  EXPECT_EQ("primary,validator",
            ReadFile(build_path.AppendASCII("obj/validator/validator.tag")));
  std::string toolchain_ninja =
      ReadFile(build_path.AppendASCII("toolchain.ninja"));
  EXPECT_TRUE(toolchain_ninja.contains("|@ obj/validator/validator.tag"))
      << toolchain_ninja;
}

// Verifies that failures during both async Starlark rule execution and
// post-resolution target checks propagate without deadlocking the scheduler.
TEST(GenCommandTest, AsyncStarlarkRuleErrors) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("rules.scl")), R"scl(
load("//builtins:rules.scl", _group = "group")

def _ok(ctx):
    return []

def _fail(ctx):
    fail("boom")

ok_rule = rule(implementation = _ok, parent = _group)
fail_rule = rule(implementation = _fail, parent = _group)
)scl");

  auto run_gen = [&](const char* out_dir, std::string_view build_gn) {
    WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), std::string(R"gn(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}
)gn") + std::string(build_gn));
    base::test::ScopedCommandLine global_cmdline;
    base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
    cmdline->AppendSwitchPath(switches::kRoot, in_path);
    cmdline->AppendSwitch(switches::kQuiet);
    MsgLoop msg_loop;
    ScopedBufferedOutput buffered_out;
    EXPECT_NE(0,
              commands::RunGen({FilePathToUTF8(in_path.AppendASCII(out_dir))}));
    std::string output;
    for (const auto& item : buffered_out.GetItems())
      output += item.output;
    return output;
  };

  std::string rule_err = run_gen("out_rule_err", R"gn(
load(":rules.scl", "fail_rule")
fail_rule("bad") {}
)gn");
  EXPECT_TRUE(rule_err.contains("boom")) << rule_err;

  std::string check_err = run_gen("out_check_err", R"gn(
load(":rules.scl", "ok_rule")
ok_rule("dep") {
  testonly = true
}
ok_rule("consumer") {
  deps = [ ":dep" ]
}
)gn");
  EXPECT_TRUE(check_err.contains("Test-only dependency not allowed."))
      << check_err;
}

TEST(GenCommandTest, StarlarkPackageAndVisibility) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("rules.scl")), R"scl(
def _ok(ctx):
    return []

ok_rule = rule(
    implementation = _ok,
    attrs = {"deps": attr.label_list()},
)
)scl");

  // //:consumer depends on //pkg:target across packages to verify BUILD.scl
  // default private visibility.
  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"gn(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

group("consumer") {
  deps = [ "//pkg:target" ]
}
)gn");

  // Verify end-to-end cross-package visibility between //:consumer and
  // //pkg:target.
  base::CreateDirectory(in_path.Append(FILE_PATH_LITERAL("pkg")));
  auto run_pkg_scl = [&](const char* out_dir, const char* pkg_scl,
                         const char* expected_err) {
    WriteFile(in_path.Append(FILE_PATH_LITERAL("pkg/BUILD.scl")), pkg_scl);
    base::test::ScopedCommandLine global_cmdline;
    base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
    cmdline->AppendSwitchPath(switches::kRoot, in_path);
    cmdline->AppendSwitch(switches::kQuiet);
    MsgLoop msg_loop;
    ScopedBufferedOutput buffered_out;
    int exit_code =
        commands::RunGen({FilePathToUTF8(in_path.AppendASCII(out_dir))});
    std::string output;
    for (const auto& item : buffered_out.GetItems())
      output += item.output;
    if (expected_err) {
      EXPECT_NE(0, exit_code) << output;
      EXPECT_TRUE(output.contains(expected_err)) << output;
    } else {
      EXPECT_EQ(0, exit_code) << output;
    }
  };

  run_pkg_scl("out_twice", R"scl(
load("//:rules.scl", "ok_rule")
package(default_visibility = ["//visibility:public"])
package(default_visibility = ["//visibility:private"])
ok_rule(name = "target")
)scl",
              "package() can only be called once");

  run_pkg_scl("out_after", R"scl(
load("//:rules.scl", "ok_rule")
ok_rule(name = "target")
package(default_visibility = ["//visibility:public"])
)scl",
              "package() must be called before any rules");

  // BUILD.scl targets default to private visibility ([":*"]) when neither
  // visibility nor package(default_visibility = ...) is set.
  run_pkg_scl("out_priv", R"scl(
load("//:rules.scl", "ok_rule")
ok_rule(name = "target")
)scl",
              "Dependency not allowed.");

  // Positive visibility cases: package(default_visibility = ...) and explicit
  // target visibility allow //:consumer to depend on //pkg:target.
  run_pkg_scl("out_pkg_public", R"scl(
load("//:rules.scl", "ok_rule")
package(default_visibility = ["//visibility:public"])
ok_rule(name = "target")
)scl",
              nullptr);

  run_pkg_scl("out_pkg_root", R"scl(
load("//:rules.scl", "ok_rule")
package(default_visibility = ["//:__pkg__"])
ok_rule(name = "target")
)scl",
              nullptr);

  run_pkg_scl("out_target_public", R"scl(
load("//:rules.scl", "ok_rule")
ok_rule(name = "target", visibility = ["//visibility:public"])
)scl",
              nullptr);
}

TEST(GenCommandTest, StarlarkSelect) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("rules.scl")), R"scl(
load("//builtins:providers.scl", "SelectableInfo")
load("//builtins:rules.scl", _source_set = "source_set")

def _cond_impl(ctx):
    return [SelectableInfo(matched = ctx.attr.matched)]

cond_rule = rule(
    implementation = _cond_impl,
    attrs = {"matched": attr.bool(mandatory = True)},
)

def _empty_impl(ctx):
    return []

consumer_rule = rule(
    implementation = _empty_impl,
    attrs = {"msg": attr.string()},
)

plain_rule = rule(implementation = _empty_impl)

source_set_rule = rule(implementation = _empty_impl, parent = _source_set)
my_select = select({"//:cond_true": ["//:not_a_cond"]})
)scl");

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"gn(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

load(":rules.scl", "cond_rule", "plain_rule")

cond_rule("cond_true") {
  matched = true
}

cond_rule("cond_true_alt") {
  matched = true
}

cond_rule("cond_false") {
  matched = false
}

plain_rule("not_a_cond") {
}

group("root") {
  deps = [ "//pkg:target" ]
}
)gn");

  base::CreateDirectory(in_path.Append(FILE_PATH_LITERAL("pkg")));
  auto run_gen_expect_err = [&](const char* out_dir, const char* expected_err) {
    base::test::ScopedCommandLine global_cmdline;
    base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
    cmdline->AppendSwitchPath(switches::kRoot, in_path);
    cmdline->AppendSwitch(switches::kQuiet);
    MsgLoop msg_loop;
    ScopedBufferedOutput buffered_out;
    int exit_code =
        commands::RunGen({FilePathToUTF8(in_path.AppendASCII(out_dir))});
    std::string output;
    for (const auto& item : buffered_out.GetItems())
      output += item.output;
    EXPECT_NE(0, exit_code) << output;
    EXPECT_TRUE(output.contains(expected_err)) << output;
  };

  auto run_select_scl = [&](const char* out_dir, const char* attr_expr,
                            const char* expected_err) {
    WriteFile(
        in_path.Append(FILE_PATH_LITERAL("pkg/BUILD.scl")), std::string(R"scl(
load("//:rules.scl", "consumer_rule")
package(default_visibility = ["//visibility:public"])
consumer_rule(
    name = "target",
    )scl") + attr_expr + "\n)");
    run_gen_expect_err(out_dir, expected_err);
  };

  // Multiple matching conditions error as ambiguous.
  run_select_scl("out_ambig",
                 R"scl(msg = select({
        "//:cond_true": "a",
        "//:cond_true_alt": "b",
    }))scl",
                 "Multiple select() conditions matched");

  // Condition targets without SelectableInfo error.
  run_select_scl("out_missing_info",
                 R"scl(msg = select({"//:not_a_cond": "a"}))scl",
                 "does not provide SelectableInfo");

  // No match without //conditions:default reports no_match_error.
  run_select_scl(
      "out_no_match",
      R"scl(msg = select({"//:cond_false": "a"}, no_match_error = "custom no match"))scl",
      "custom no match");

  // Built-in GN passthrough attributes (visibility, testonly, kwargs) do not
  // support select().
  run_select_scl(
      "out_visibility",
      R"scl(visibility = select({"//:cond_true": ["//visibility:public"]}))scl",
      "visibility");

  run_select_scl("out_testonly",
                 R"scl(testonly = select({"//:cond_true": True}))scl",
                 "testonly");

  // Passthrough GN kwargs (e.g., deps on a source_set) do not support
  // select().
  WriteFile(in_path.Append(FILE_PATH_LITERAL("pkg/BUILD.scl")), "");
  WriteFile(in_path.Append(FILE_PATH_LITERAL("pkg/BUILD.gn")), R"gn(
load("//:rules.scl", "my_select", "source_set_rule")
source_set_rule("target") {
  deps = my_select
}
)gn");
  run_gen_expect_err("out_deps_passthrough", "This is not a list.");
}

TEST(GenCommandTest, StarlarkOverrideBuiltin) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("rules.scl")), R"scl(
load("//builtins:rules.scl", _source_set = "source_set")

def _impl(ctx):
    if ctx.attr.defines != ["STARLARK_ONLY_DEFINE"]:
        fail("unexpected defines: %r" % (ctx.attr.defines,))
    return []

override_defines_rule = rule(
    implementation = _impl,
    parent = _source_set,
    attrs = {"defines": attr.string_list(override_builtin = True)},
)
)scl");

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"gn(
toolchain("toolchain") {
  tool("cxx") {
    command = "cxx {{source}} -o {{output}}"
    outputs = ["{{source_out_dir}}/{{label_name}}.{{source_name_part}}.o"]
  }
  tool("stamp") {
    command = "touch {{output}}"
  }
}

load(":rules.scl", "override_defines_rule")

override_defines_rule("target") {
  sources = [ "foo.cc" ]
  defines = [ "STARLARK_ONLY_DEFINE" ]
}
)gn");

  base::test::ScopedCommandLine global_cmdline;
  base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
  cmdline->AppendSwitchPath(switches::kRoot, in_path);
  cmdline->AppendSwitch(switches::kQuiet);
  MsgLoop msg_loop;
  {
    ScopedBufferedOutput buffered_out;
    int exit_code =
        commands::RunGen({FilePathToUTF8(in_path.AppendASCII("out"))});
    std::string output;
    for (const auto& item : buffered_out.GetItems())
      output += item.output;
    EXPECT_EQ(0, exit_code) << output;
  }

  std::string ninja_contents;
  ASSERT_TRUE(base::ReadFileToString(
      in_path.Append(FILE_PATH_LITERAL("out/obj/target.ninja")),
      &ninja_contents));
  EXPECT_FALSE(ninja_contents.contains("STARLARK_ONLY_DEFINE"))
      << ninja_contents;
}

TEST(GenCommandTest, StarlarkAlias) {
  base::ScopedTempDir in_temp_dir;
  base::FilePath in_path =
      CreateSourceRoot(&in_temp_dir, kMinimalDotfile, kToolchainBuildConfig);
  WriteFile(in_path.Append(FILE_PATH_LITERAL("rules.scl")), R"scl(
load("//builtins:providers.scl", "SelectableInfo")

MyInfo = provider(fields = ["val"])

def _prov_impl(ctx):
    return [MyInfo(val = "hello"), SelectableInfo(matched = True)]

prov_rule = rule(implementation = _prov_impl)

def _check_impl(ctx):
    if ctx.attr.dep[MyInfo].val != "hello":
        fail("unexpected val: %r" % (ctx.attr.dep[MyInfo].val,))
    if str(ctx.attr.dep.label) != "//real:target":
        fail("unexpected label: %r" % (str(ctx.attr.dep.label),))
    if ctx.attr.selected != "yes":
        fail("unexpected selected: %r" % (ctx.attr.selected,))
    return []

check_rule = rule(
    implementation = _check_impl,
    attrs = {
        "dep": attr.label(mandatory = True),
        "selected": attr.string(mandatory = True),
    },
)
)scl");

  base::CreateDirectory(in_path.Append(FILE_PATH_LITERAL("real")));
  base::CreateDirectory(in_path.Append(FILE_PATH_LITERAL("aliases")));
  base::CreateDirectory(in_path.Append(FILE_PATH_LITERAL("consumer")));

  WriteFile(in_path.Append(FILE_PATH_LITERAL("BUILD.gn")), R"gn(
toolchain("toolchain") {
  tool("stamp") {
    command = "touch {{output}}"
  }
}

group("root") {
  deps = [ "//consumer:c" ]
}
)gn");

  WriteFile(in_path.Append(FILE_PATH_LITERAL("consumer/BUILD.scl")), R"scl(
load("//:rules.scl", "check_rule")
package(default_visibility = ["//visibility:public"])

check_rule(
    name = "c",
    dep = "//aliases:chained",
    selected = select({"//aliases:selected": "yes", "//conditions:default": "no"}),
)
)scl");

  auto run_case = [&](const char* out_dir, const char* real_scl,
                      const char* aliases_scl, const char* expected_err) {
    WriteFile(in_path.Append(FILE_PATH_LITERAL("real/BUILD.scl")), real_scl);
    WriteFile(in_path.Append(FILE_PATH_LITERAL("aliases/BUILD.scl")),
              aliases_scl);
    base::test::ScopedCommandLine global_cmdline;
    base::CommandLine* cmdline = global_cmdline.GetProcessCommandLine();
    cmdline->AppendSwitchPath(switches::kRoot, in_path);
    cmdline->AppendSwitch(switches::kQuiet);
    MsgLoop msg_loop;
    ScopedBufferedOutput buffered_out;
    int exit_code =
        commands::RunGen({FilePathToUTF8(in_path.AppendASCII(out_dir))});
    std::string output;
    for (const auto& item : buffered_out.GetItems())
      output += item.output;
    if (expected_err) {
      EXPECT_NE(0, exit_code) << output;
      EXPECT_TRUE(output.contains(expected_err)) << output;
    } else {
      EXPECT_EQ(0, exit_code) << output;
    }
  };

  const char* public_real = R"scl(
load("//:rules.scl", "prov_rule")
package(default_visibility = ["//visibility:public"])
prov_rule(name = "target")
)scl";

  const char* public_aliases = R"scl(
package(default_visibility = ["//visibility:public"])
alias(name = "direct", actual = "//real:target")
alias(name = "chained", actual = ":direct")
alias(name = "selected", actual = select({":direct": "//real:target"}))
)scl";

  // Direct, chained, select()-valued, and condition-key aliases all resolve.
  run_case("out_ok", public_real, public_aliases, nullptr);

  // caller -> alias visibility violation.
  run_case("out_vis_caller", public_real, R"scl(
alias(name = "direct", actual = "//real:target", visibility = ["//aliases:__pkg__"])
alias(name = "chained", actual = ":direct", visibility = ["//visibility:public"])
alias(name = "selected", actual = "//real:target", visibility = ["//aliases:__pkg__"])
)scl",
           "Dependency not allowed");

  // alias -> actual visibility violation.
  run_case("out_vis_actual", R"scl(
load("//:rules.scl", "prov_rule")
prov_rule(name = "target")
)scl",
           public_aliases, "Dependency not allowed");

  // caller (non-testonly) -> alias (testonly) violation.
  run_case("out_testonly_caller", public_real, R"scl(
package(default_visibility = ["//visibility:public"])
alias(name = "direct", actual = "//real:target", testonly = True)
alias(name = "chained", actual = ":direct", testonly = True)
alias(name = "selected", actual = "//real:target")
)scl",
           "testonly");

  // alias (non-testonly) -> actual (testonly) violation.
  run_case("out_testonly_actual", R"scl(
load("//:rules.scl", "prov_rule")
package(default_visibility = ["//visibility:public"])
prov_rule(name = "target", testonly = True)
)scl",
           public_aliases, "testonly");
}
