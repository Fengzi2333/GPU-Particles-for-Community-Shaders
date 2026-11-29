  const bool xyCase=argc>3&&std::string(argv[3])=="xy";
  const auto base=Execute(r.Get(),1,false,true);
  const auto attenuated=Execute(r.Get(),.25f,true,true);
  const double ratio=attenuated[0]/base[0];
  if(xyCase){
   const double expected=LegacyScatteringOracle::PublicQuery(.5,.5,.5,.25);
   Check(std::abs(expected-.5)<1e-12,"independent optical-depth bilinear midpoint is geometric, not RGB interpolation");
   Check(std::abs(expected-.625)>.1,"XY model differs materially from linear transmission interpolation");
   std::cout<<"APPLY_XY ratio="<<ratio<<" independent_public_double="<<expected<<'\n';
   Check(std::isfinite(ratio)&&std::abs(ratio-expected)<3e-5,"Apply public XY bilinear matches independent double oracle");
  }else{
   const double historical=LegacyScatteringOracle::Integrated(false);
   const double expected=LegacyScatteringOracle::Integrated(true);
   const double continuous=1-.75*(1-std::exp(-.35))/(1-std::exp(-.7));
   std::cout<<"APPLY_PUBLIC ratio="<<ratio<<" historical_hard_double="<<historical<<" independent_public_double="<<expected<<" continuous_hard_double="<<continuous<<'\n';
   Check(std::abs(historical-.580325383261527)<1e-12,"historical hard-step diagnostic preserved");
   Check(std::abs(expected-historical)>.02,"public coverage model must differ materially from historical hard step");
   Check(std::isfinite(ratio)&&ratio>=0&&ratio<=1&&std::abs(ratio-expected)<3e-5,"Apply 16 native-weighted samples match independent public-query double oracle");
   Check(std::abs(ratio-continuous)<.07,"16 sample quadrature bounded against continuous step integral");
  }
  return 0;
