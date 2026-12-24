// The entry point run.js gives VSCode: runs one suite in the extension host.
"use strict";

const fs = require("fs");
const path = require("path");
const { workbench } = require("./helpers");

exports.run = async () => {
  const { NAJA_SCHEMATIC_TEST_SUITE: name, NAJA_SCHEMATIC_TEST_REPORT: report,
          NAJA_SCHEMATIC_TEST_SCREENSHOTS: screenshots } = process.env;
  try {
    await require(`./suites/${name}`)();
    fs.writeFileSync(report, "passed");
  } catch (error) {
    fs.writeFileSync(report, error.stack);
    if (screenshots) {
      try {
        fs.mkdirSync(screenshots, { recursive: true });
        await (await workbench()).screenshot({ path: path.join(screenshots, `${name}.png`) });
      } catch (e) {
        fs.appendFileSync(report, `\n(no screenshot: ${e.message})`);
      }
    }
    throw error;
  }
};
