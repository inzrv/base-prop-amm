// SPDX-License-Identifier: UNLICENSED
pragma solidity 0.8.30;

// Foundry cheatcodes used by the contract tests.
interface Vm {
    function expectEmit(bool, bool, bool, bool, address) external;
    function expectRevert(bytes4) external;
    function prank(address) external;
    function startPrank(address) external;
    function stopPrank() external;
    function warp(uint256) external;
}

Vm constant vm = Vm(address(uint160(uint256(keccak256("hevm cheat code")))));
