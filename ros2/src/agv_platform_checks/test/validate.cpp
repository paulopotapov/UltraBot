// Prints everything that the certificate check of agv-platform decides about a file and a key.
#include <iostream>

#include "certified_params_validator.hpp"

int main(int, char ** argv)
{
  CertifiedParamsValidator validator(argv[1], argv[2]);
  const bool accepted = validator.loadAndValidate();
  std::cout << "accepted " << accepted << "\n";
  const auto info = validator.getCertificationInfo();
  std::cout << info.hash << "|" << info.date << "|" << info.certified_by << "|" << info.certificate_id
            << "|" << info.valid_until << "|" << info.project_version << "\n";
  for (const auto & [name, value] : validator.getAllParameters()) {
    std::cout << name << "=" << value << "\n";
  }
  return 0;
}
