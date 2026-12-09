// See LICENSE for license details.

#include "branch_predictor.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <dlfcn.h>

static std::map<std::string, branch_predictor_factory_t>& branch_predictors()
{
  static std::map<std::string, branch_predictor_factory_t> v;
  return v;
}

static std::set<std::string>& digest_predictors()
{
  static std::set<std::string> v;
  return v;
}

void register_branch_predictor(const char* name, branch_predictor_factory_t f)
{
  branch_predictors()[name] = f;
}

void register_branch_predictor_rd(const char* name, branch_predictor_factory_t f)
{
  branch_predictors()[name] = f;
  digest_predictors().insert(name);
}

bool branch_predictor_has_digests(const char* name)
{
  return digest_predictors().count(name) != 0;
}

static std::set<std::string>& cbp_predictors()
{
  static std::set<std::string> v;
  return v;
}

void register_branch_predictor_cbp(const char* name, branch_predictor_factory_t f)
{
  branch_predictors()[name] = f;
  cbp_predictors().insert(name);
}

bool branch_predictor_is_cbp(const char* name)
{
  return cbp_predictors().count(name) != 0;
}

branch_predictor_factory_t find_branch_predictor(const char* name,
                                                 const char* search_dir)
{
  if (branch_predictors().count(name))
    return branch_predictors()[name];

  // Try to find predictor xyz by loading libxyz.so, which should register it
  // with REGISTER_BRANCH_PREDICTOR.
  std::string libname = std::string("lib") + name + ".so";
  if (search_dir) {
    std::string libpath = std::string(search_dir) + "/" + libname;
    if (dlopen(libpath.c_str(), RTLD_NOW) && branch_predictors().count(name))
      return branch_predictors()[name];
  }
  if (dlopen(libname.c_str(), RTLD_NOW)) {
    if (branch_predictors().count(name))
      return branch_predictors()[name];
    fprintf(stderr, "'%s' does not register branch predictor '%s'\n",
            libname.c_str(), name);
    exit(-1);
  }
  std::string liberr = dlerror();

  // Then the library of predictors that ships with spike.
  const char* libdefault = "libbpred.so";
  if (dlopen(libdefault, RTLD_NOW) && branch_predictors().count(name))
    return branch_predictors()[name];

  fprintf(stderr, "couldn't find branch predictor '%s' (tried '%s': %s; "
          "and '%s')\n", name, libname.c_str(), liberr.c_str(), libdefault);
  exit(-1);
}

std::vector<std::string> read_branch_predictor_list(const char* path)
{
  std::ifstream in(path);
  if (!in) {
    fprintf(stderr, "Unable to open branch predictor list '%s'\n", path);
    exit(-1);
  }

  std::vector<std::string> names;
  std::string line;
  while (std::getline(in, line)) {
    line = line.substr(0, line.find('#'));
    size_t start = line.find_first_not_of(" \t\r");
    if (start == std::string::npos)
      continue;
    size_t end = line.find_last_not_of(" \t\r");
    names.push_back(line.substr(start, end - start + 1));
  }
  return names;
}
