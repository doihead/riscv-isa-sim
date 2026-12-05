// See LICENSE for license details.

#include "branch_predictor.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <dlfcn.h>

static std::map<std::string, branch_predictor_factory_t>& branch_predictors()
{
  static std::map<std::string, branch_predictor_factory_t> v;
  return v;
}

void register_branch_predictor(const char* name, branch_predictor_factory_t f)
{
  branch_predictors()[name] = f;
}

branch_predictor_factory_t find_branch_predictor(const char* name)
{
  if (branch_predictors().count(name))
    return branch_predictors()[name];

  // Try to find predictor xyz by loading libxyz.so, which should register it
  // with REGISTER_BRANCH_PREDICTOR.
  std::string libname = std::string("lib") + name + ".so";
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
