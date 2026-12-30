{ lib
, stdenv
, gnumake
, makeWrapper
, nasm
, binutils
}:

stdenv.mkDerivation {
  pname = "e-lang";
  version = "0.5.0";

  src = ./.;

  nativeBuildInputs = [ gnumake makeWrapper ];
  buildInputs = [ nasm binutils ];

  enableParallelBuilding = true;

  buildPhase = ''
    runHook preBuild
    rm -rf build essc essvm
    make CC="${stdenv.cc.targetPrefix}cc"
    runHook postBuild
  '';

  doCheck = true;
  checkPhase = "make test-apps test-tools test-lib";

  installPhase = ''
    runHook preInstall
    install -Dm755 essc $out/bin/essc
    install -Dm755 essvm $out/bin/essvm
    install -Dm644 LICENSE $out/share/licenses/e-lang/LICENSE
    mkdir -p $out/share/doc/e-lang $out/share/e-lang
    cp -r README.md docs releases tools demos $out/share/doc/e-lang/
    cp -r lib $out/share/e-lang/lib
    wrapProgram $out/bin/essc --prefix PATH : ${lib.makeBinPath [ nasm binutils ]}
    runHook postInstall
  '';

  meta = {
    homepage = "https://github.com";
    description = "A lightweight universal systems programming language with a strict C99 compiler";
    license = lib.licenses.bsd2;
    mainProgram = "essc";
    platforms = lib.platforms.unix;
  };
}
