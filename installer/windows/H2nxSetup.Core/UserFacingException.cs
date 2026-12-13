using System;

namespace H2nxSetup.Core
{
    /// <summary>A problem the player can fix; its message is shown as it is.</summary>
    public class UserFacingException : Exception
    {
        public UserFacingException(string message) : base(message) { }
    }
}
