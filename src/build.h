#ifndef ESS_BUILD_H
#define ESS_BUILD_H

/* Runs a build.ess script: the E// source is parsed and interpreted, its
 * build_* calls fill a manifest, and the manifest is executed. `essc_arg0` is
 * the compiler path used for each registered executable target. */
int build_run(const char *essc_arg0, int argc, char **argv);

#endif /* ESS_BUILD_H */
